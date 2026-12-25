/** How many objects there are of each class once the garbage is gone: what should have gone shows. */
export const census = (): Readonly<Record<string, number>> => {
  Bun.gc(true);
  const { nodes, nodeClassNames } = Bun.generateHeapSnapshot();
  const all: Record<string, number> = {};
  for (let at = 2; at < nodes.length; at += 4) {
    const name = nodeClassNames[nodes[at] ?? 0] ?? '';
    all[name] = (all[name] ?? 0) + 1;
  }
  return all;
};
