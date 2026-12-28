export const esc = (s: string) =>
  s.replace(/[&<>"']/g, (c) => ({ "&": "&amp;", "<": "&lt;", ">": "&gt;", '"': "&quot;", "'": "&#39;" })[c] as string);

// The text of HTML made here or by Bun, which escape these five and nothing else.
export const unesc = (s: string) =>
  s.replace(/&(lt|gt|quot|amp|#39);/g, (_, e: string) => ({ lt: "<", gt: ">", quot: '"', amp: "&", "#39": "'" })[e] as string);
