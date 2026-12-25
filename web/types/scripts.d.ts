// A script for a server is a file of its own, read as text: `import x from './x.sh' with { type: 'text' }`.
// Ambient because an import cannot reach a declaration file.
declare module '*.sh' {
  const text: string;
  export = text;
}
declare module '*.awk' {
  const text: string;
  export = text;
}
declare module '*.conf' {
  const text: string;
  export = text;
}
