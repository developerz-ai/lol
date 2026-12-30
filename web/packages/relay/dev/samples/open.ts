// A spreadsheet of LibreOffice: a zip of XML as well, and all of its sheets in one part.
import type { Bytes } from './bytes';
import { zip } from './packed';

const NAMES = ['office', 'table', 'text', 'style']
  .map((name) => `xmlns:${name}="urn:oasis:names:tc:opendocument:xmlns:${name}:1.0"`)
  .join(' ');
const SHEETS = 'application/vnd.oasis.opendocument.spreadsheet';
/** As many as a sheet has: LibreOffice says of the empty ones behind the last how often they come. */
const [ROWS, COLUMNS] = [1_048_576, 16_384];

/** `inside`: what stands in its `office:spreadsheet`. */
export const opened = (inside: string, more: Readonly<Record<string, string>> = {}): Bytes =>
  zip({
    mimetype: SHEETS,
    'content.xml': `<?xml version="1.0" encoding="UTF-8"?>
<office:document-content ${NAMES} office:version="1.3"><office:automatic-styles><style:style style:name="ta1" style:family="table"><style:table-properties table:display="true"/></style:style><style:style style:name="ta2" style:family="table"><style:table-properties table:display="false"/></style:style></office:automatic-styles><office:body><office:spreadsheet>${inside}</office:spreadsheet></office:body></office:document-content>`,
    'META-INF/manifest.xml': `<manifest:manifest xmlns:manifest="urn:oasis:names:tc:opendocument:xmlns:manifest:1.0"><manifest:file-entry manifest:full-path="/" manifest:media-type="${SHEETS}"/><manifest:file-entry manifest:full-path="content.xml" manifest:media-type="text/xml"/></manifest:manifest>`,
    ...more,
  });

/** What lies on the shelves of a shop, what a shelf may cost, and rates that are kept out of sight. */
export const stock = (): Bytes => {
  const cell = (says: string, shown: string, many = 1): string =>
    `<table:table-cell${many > 1 ? ` table:number-columns-repeated="${many}"` : ''} ${says}><text:p>${shown}</text:p></table:table-cell>`;
  const text = (words: string): string => cell('office:value-type="string"', words);
  const row = (cells: string, many = 1): string =>
    `<table:table-row${many > 1 ? ` table:number-rows-repeated="${many}"` : ''}>${cells}</table:table-row>`;
  const empty = (many: number): string =>
    `<table:table-cell table:number-columns-repeated="${many}"/>`;
  const table = (name: string, style: string, rows: string): string =>
    `<table:table table:name="${name}" table:style-name="${style}"><table:table-column table:number-columns-repeated="${COLUMNS}"/>${rows}</table:table>`;
  const things: readonly (readonly [what: string, count: number, cents: number, share: number])[] =
    [
      ['Boxes, small', 1_200, 45, 0.6],
      ['Boxes, large', 340, 120, 0.17],
      ['Tape', 85, 310, 0.0425],
      ['Labels<text:s text:c="2"/>&amp; stamps', 375, 9, 0.1875],
    ];
  const money = (cents: number): string =>
    cell(
      `office:value-type="currency" office:currency="EUR" office:value="${cents / 100}"`,
      `${(cents / 100).toFixed(2).replace('.', ',')} €`,
    );
  const shelves = [
    row(['What', 'Count', 'Price', 'Share', 'Counted on'].map(text).join('') + empty(COLUMNS - 5)),
    ...things.map(([what, count, cents, share], at) =>
      row(
        text(what) +
          cell(`office:value-type="float" office:value="${count}"`, String(count)) +
          money(cents) +
          cell(
            `office:value-type="percentage" office:value="${share}"`,
            `${String(share * 100).replace('.', ',')} %`,
          ) +
          cell(
            `office:value-type="date" office:date-value="2026-03-0${at + 1}"`,
            `0${at + 1}.03.2026`,
          ) +
          empty(COLUMNS - 5),
      ),
    ),
    row(empty(COLUMNS), ROWS - things.length - 1),
  ];
  return opened(
    [
      table('Stock', 'ta1', shelves.join('')),
      // The same line for each shelf, which is written once.
      table('Shelves', 'ta1', row(text('a shelf') + money(1500), 24) + row(empty(2), ROWS - 24)),
      table(
        'Rates',
        'ta2',
        row(text('USD') + cell('office:value-type="float" office:value="1.08"', '1,08')),
      ),
    ].join(''),
  );
};
