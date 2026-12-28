// Files of the libraries that a build takes in as text: `with { type: 'text' }`, or as `base64`.
declare module 'pdfjs-dist/build/pdf.worker.min.mjs' {
  const text: string;
  export = text;
}
declare module 'pdfjs-dist/wasm/*' {
  const base64: string;
  export = base64;
}
declare module 'pdfjs-dist/standard_fonts/*' {
  const base64: string;
  export = base64;
}
