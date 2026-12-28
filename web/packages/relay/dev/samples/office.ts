// Files of Word and Excel: each a zip of XML.
import type { Bytes } from './bytes';
import { zip } from './packed';
import { picture } from './pictures';

const W = 'http://schemas.openxmlformats.org/wordprocessingml/2006/main';
export const R = 'http://schemas.openxmlformats.org/officeDocument/2006/relationships';
export const PACKAGE = 'http://schemas.openxmlformats.org/package/2006';

export const docx = (): Bytes => {
  const paragraph = (text: string, properties = '', run = ''): string =>
    `<w:p><w:pPr>${properties}</w:pPr><w:r><w:rPr>${run}</w:rPr><w:t xml:space="preserve">${text}</w:t></w:r></w:p>`;
  const heading = (level: number, text: string) =>
    paragraph(text, `<w:pStyle w:val="Heading${level}"/>`);
  const item = (text: string, list: number) =>
    paragraph(text, `<w:numPr><w:ilvl w:val="0"/><w:numId w:val="${list}"/></w:numPr>`);
  const row = (...cells: readonly string[]): string =>
    `<w:tr>${cells.map((cell) => `<w:tc><w:tcPr><w:tcW w:w="3000" w:type="dxa"/></w:tcPr>${paragraph(cell)}</w:tc>`).join('')}</w:tr>`;
  const edges = ['top', 'left', 'bottom', 'right', 'insideH', 'insideV']
    .map((edge) => `<w:${edge} w:val="single" w:sz="4" w:color="999999"/>`)
    .join('');
  const image = `<w:p><w:r><w:drawing><wp:inline xmlns:wp="http://schemas.openxmlformats.org/drawingml/2006/wordprocessingDrawing"><wp:extent cx="3810000" cy="2381250"/><a:graphic xmlns:a="http://schemas.openxmlformats.org/drawingml/2006/main"><a:graphicData uri="http://schemas.openxmlformats.org/drawingml/2006/picture"><pic:pic xmlns:pic="http://schemas.openxmlformats.org/drawingml/2006/picture"><pic:blipFill><a:blip r:embed="rId3"/></pic:blipFill><pic:spPr><a:xfrm><a:off x="0" y="0"/><a:ext cx="3810000" cy="2381250"/></a:xfrm></pic:spPr></pic:pic></a:graphicData></a:graphic></wp:inline></w:drawing></w:r></w:p>`;
  const link = (id: string, text: string) =>
    `<w:p><w:hyperlink r:id="${id}"><w:r><w:t>${text}</w:t></w:r></w:hyperlink></w:p>`;
  const style = (level: number, size: number) =>
    `<w:style w:type="paragraph" w:styleId="Heading${level}"><w:name w:val="heading ${level}"/><w:pPr><w:spacing w:before="240" w:after="120"/><w:outlineLvl w:val="${level - 1}"/></w:pPr><w:rPr><w:b/><w:sz w:val="${size}"/></w:rPr></w:style>`;
  const list = (id: number, format: string, text: string) =>
    `<w:abstractNum w:abstractNumId="${id}"><w:lvl w:ilvl="0"><w:start w:val="1"/><w:numFmt w:val="${format}"/><w:lvlText w:val="${text}"/><w:pPr><w:ind w:left="720" w:hanging="360"/></w:pPr></w:lvl></w:abstractNum>`;
  return zip({
    '[Content_Types].xml': `<Types xmlns="${PACKAGE}/content-types"><Default Extension="rels" ContentType="application/vnd.openxmlformats-package.relationships+xml"/><Default Extension="xml" ContentType="application/xml"/><Default Extension="png" ContentType="image/png"/><Override PartName="/word/document.xml" ContentType="application/vnd.openxmlformats-officedocument.wordprocessingml.document.main+xml"/></Types>`,
    '_rels/.rels': `<Relationships xmlns="${PACKAGE}/relationships"><Relationship Id="rId1" Type="${R}/officeDocument" Target="word/document.xml"/></Relationships>`,
    'word/_rels/document.xml.rels': `<Relationships xmlns="${PACKAGE}/relationships"><Relationship Id="rId1" Type="${R}/styles" Target="styles.xml"/><Relationship Id="rId2" Type="${R}/numbering" Target="numbering.xml"/><Relationship Id="rId3" Type="${R}/image" Target="media/image1.png"/><Relationship Id="rId4" Type="${R}/hyperlink" Target="https://example.com/orders" TargetMode="External"/><Relationship Id="rId5" Type="${R}/hyperlink" Target="javascript:void(globalThis.ran=true)" TargetMode="External"/></Relationships>`,
    'word/styles.xml': `<w:styles xmlns:w="${W}"><w:docDefaults><w:rPrDefault><w:rPr><w:rFonts w:ascii="Calibri" w:hAnsi="Calibri"/><w:sz w:val="22"/></w:rPr></w:rPrDefault><w:pPrDefault><w:pPr><w:spacing w:after="160" w:line="259" w:lineRule="auto"/></w:pPr></w:pPrDefault></w:docDefaults>${style(1, 40)}${style(2, 28)}</w:styles>`,
    'word/numbering.xml': `<w:numbering xmlns:w="${W}">${list(1, 'bullet', '•')}${list(2, 'decimal', '%1.')}<w:num w:numId="1"><w:abstractNumId w:val="1"/></w:num><w:num w:numId="2"><w:abstractNumId w:val="2"/></w:num></w:numbering>`,
    'word/media/image1.png': picture(),
    'word/document.xml': `<w:document xmlns:w="${W}" xmlns:r="${R}"><w:body>
${heading(1, 'Refunds in the first quarter')}
${paragraph('Of 1,204 orders 37 came back. Most of them were damaged on their way, and two were never sent.')}
${heading(2, 'What we do')}
${item('The parcel is weighed when it leaves.', 1)}${item('A photo shows how it was packed.', 1)}${item('The money goes back the same day.', 1)}
${heading(2, 'In this order')}
${item('Ask for a photo.', 2)}${item('Send the new one.', 2)}
${heading(2, 'By month')}
<w:tbl><w:tblPr><w:tblW w:w="0" w:type="auto"/><w:tblBorders>${edges}</w:tblBorders></w:tblPr><w:tblGrid><w:gridCol w:w="3000"/><w:gridCol w:w="3000"/><w:gridCol w:w="3000"/></w:tblGrid>
${row('Month', 'Orders', 'Back')}${row('January', '380', '14')}${row('February', '402', '12')}${row('March', '422', '11')}</w:tbl>
${paragraph('')}${image}
${link('rId4', 'All orders on the web')}${link('rId5', 'A link that is none')}
<w:sectPr><w:pgSz w:w="11906" w:h="16838"/><w:pgMar w:top="1417" w:right="1417" w:bottom="1134" w:left="1417"/></w:sectPr>
</w:body></w:document>`,
  });
};

const S = 'http://schemas.openxmlformats.org/spreadsheetml/2006/main';

export interface Sheet {
  readonly name: string;
  readonly isHidden?: boolean;
  /** The `<row>`s, and what stands after them: `<mergeCells>`. */
  readonly rows: string;
  readonly after?: string;
}

/** Letters in bold, days, shares and money: what `s` of a cell counts, from 0. */
const LOOKS = [0, 0, 14, 164, 165, 166];
const [BOLD, DAY, ISO_DAY, SHARE, MONEY] = [1, 2, 3, 4, 5];

/** `strings`: those that cells name by their number, each as the XML inside of its `<si>`. */
export const workbook = (sheets: readonly Sheet[], strings: readonly string[]): Bytes => {
  const parts = sheets.map((_, at) => `worksheets/sheet${at + 1}.xml`);
  const type = 'application/vnd.openxmlformats-officedocument.spreadsheetml';
  const part = (name: string, is: string): string =>
    `<Override PartName="/xl/${name}" ContentType="${type}.${is}+xml"/>`;
  const relation = (id: string, is: string, target: string): string =>
    `<Relationship Id="${id}" Type="${R}/${is}" Target="${target}"/>`;
  return zip({
    '[Content_Types].xml': `<Types xmlns="${PACKAGE}/content-types"><Default Extension="rels" ContentType="application/vnd.openxmlformats-package.relationships+xml"/><Default Extension="xml" ContentType="application/xml"/>${part('workbook.xml', 'sheet.main')}${part('styles.xml', 'styles')}${part('sharedStrings.xml', 'sharedStrings')}${parts.map((name) => part(name, 'worksheet')).join('')}</Types>`,
    '_rels/.rels': `<Relationships xmlns="${PACKAGE}/relationships">${relation('rId1', 'officeDocument', 'xl/workbook.xml')}</Relationships>`,
    'xl/workbook.xml': `<workbook xmlns="${S}" xmlns:r="${R}"><workbookPr/><sheets>${sheets.map(({ name, isHidden }, at) => `<sheet name="${name}" sheetId="${at + 1}"${isHidden === true ? ' state="hidden"' : ''} r:id="rId${at + 1}"/>`).join('')}</sheets></workbook>`,
    'xl/_rels/workbook.xml.rels': `<Relationships xmlns="${PACKAGE}/relationships">${parts.map((name, at) => relation(`rId${at + 1}`, 'worksheet', name)).join('')}${relation('rIdA', 'styles', 'styles.xml')}${relation('rIdB', 'sharedStrings', 'sharedStrings.xml')}</Relationships>`,
    'xl/styles.xml': `<styleSheet xmlns="${S}"><numFmts count="3"><numFmt numFmtId="164" formatCode="yyyy-mm-dd"/><numFmt numFmtId="165" formatCode="0.0%"/><numFmt numFmtId="166" formatCode="#,##0.00 &quot;€&quot;"/></numFmts><fonts count="2"><font><sz val="11"/><name val="Calibri"/></font><font><b/><sz val="14"/><name val="Calibri"/></font></fonts><fills count="2"><fill><patternFill patternType="none"/></fill><fill><patternFill patternType="gray125"/></fill></fills><borders count="1"><border><left/><right/><top/><bottom/><diagonal/></border></borders><cellStyleXfs count="1"><xf numFmtId="0" fontId="0" fillId="0" borderId="0"/></cellStyleXfs><cellXfs count="${LOOKS.length}">${LOOKS.map((format, at) => `<xf numFmtId="${format}" fontId="${at === BOLD ? 1 : 0}" fillId="0" borderId="0" xfId="0" applyNumberFormat="1" applyFont="1"/>`).join('')}</cellXfs></styleSheet>`,
    'xl/sharedStrings.xml': `<sst xmlns="${S}" count="${strings.length}" uniqueCount="${strings.length}">${strings.map((inside) => `<si>${inside}</si>`).join('')}</sst>`,
    ...Object.fromEntries(
      sheets.map(({ rows, after = '' }, at) => [
        `xl/${parts[at]}`,
        `<worksheet xmlns="${S}"><sheetData>${rows}</sheetData>${after}</worksheet>`,
      ]),
    ),
  });
};

/** Excel counts days, and calls the first of 1900 a 1. */
const dayOf = (year: number, month: number, day: number): number =>
  Date.UTC(year, month - 1, day) / 86_400_000 + 25_569;

/** What the teams of a shop may spend, what they have spent, and rates that are kept out of sight. */
export const budget = (): Bytes => {
  const strings: string[] = [];
  const shared = (inside: string): number => {
    const at = strings.indexOf(inside);
    return at === -1 ? strings.push(inside) - 1 : at;
  };
  const text = (at: string, words: string, look = 0): string =>
    `<c r="${at}" s="${look}" t="s"><v>${shared(`<t>${words}</t>`)}</v></c>`;
  const inline = (at: string, words: string): string =>
    `<c r="${at}" t="inlineStr"><is><t xml:space="preserve">${words}</t></is></c>`;
  const number = (at: string, value: number, look = 0): string =>
    `<c r="${at}" s="${look}"><v>${value}</v></c>`;
  const sum = (at: string, formula: string, value: number, look: number): string =>
    `<c r="${at}" s="${look}"><f>${formula}</f><v>${value}</v></c>`;
  const row = (at: number, ...cells: readonly string[]): string =>
    `<row r="${at}">${cells.join('')}</row>`;

  const teams: readonly (readonly [name: string, planned: number, spent: number])[] = [
    ['Packing', 48_000, 30_000],
    ['Returns', 12_500, 13_750],
    ['Shop &amp; web', 64_000, 40_000],
    ['Photos', 3_200, 0],
  ];
  const [first, last] = [4, 3 + teams.length];
  const all = (nth: 1 | 2): number => teams.reduce((total, team) => total + team[nth], 0);
  const rich = shared(
    '<r><rPr><b/></rPr><t xml:space="preserve">Planned </t></r><r><t>2026</t></r>',
  );
  const planned = [
    row(1, text('A1', 'What we may spend', BOLD)),
    row(
      3,
      text('A3', 'Team'),
      `<c r="B3" t="s"><v>${rich}</v></c>`,
      ...['Spent', 'Share', 'Until'].map((words, at) => text(`${'CDE'[at]}3`, words)),
    ),
    ...teams.map(([name, plan, spent], at) => {
      const y = first + at;
      return row(
        y,
        text(`A${y}`, name),
        number(`B${y}`, plan, MONEY),
        number(`C${y}`, spent, MONEY),
        sum(`D${y}`, `C${y}/B${y}`, spent / plan, SHARE),
        number(`E${y}`, dayOf(2026, 3 * (at + 1), 28), ISO_DAY),
      );
    }),
    row(
      last + 1,
      text(`A${last + 1}`, 'All'),
      sum(`B${last + 1}`, `SUM(B${first}:B${last})`, all(1), MONEY),
      sum(`C${last + 1}`, `SUM(C${first}:C${last})`, all(2), MONEY),
      sum(`D${last + 1}`, `C${last + 1}/B${last + 1}`, all(2) / all(1), SHARE),
    ),
  ];
  const what = ['Boxes', 'Tape', 'Labels', 'A lamp for the photos', 'Stamps'];
  const spent = [
    row(1, ...['Day', 'What', 'Paid', 'Done'].map((words, at) => text(`${'ABCD'[at]}1`, words))),
    ...Array.from({ length: 60 }, (_, at) => {
      const y = at + 2;
      return row(
        y,
        number(`A${y}`, dayOf(2026, 1, 5 + at * 3), DAY),
        inline(`B${y}`, `${what[at % what.length]}, no. ${at + 1}`),
        number(`C${y}`, 12.5 + ((at * 37) % 400), MONEY),
        `<c r="D${y}" t="b"><v>${at % 7 === 0 ? 0 : 1}</v></c>`,
      );
    }),
  ];
  const rates = [
    row(1, text('A1', 'USD'), number('B1', 1.08)),
    row(2, text('A2', 'GBP'), number('B2', 0.86)),
    row(3, text('A3', 'None'), '<c r="B3" t="e"><f>B1/0</f><v>#DIV/0!</v></c>'),
  ];
  const sheets: readonly Sheet[] = [
    {
      name: 'Budget 2026',
      rows: planned.join(''),
      after: '<mergeCells count="1"><mergeCell ref="A1:E1"/></mergeCells>',
    },
    { name: 'Spending', rows: spent.join('') },
    { name: 'Rates', isHidden: true, rows: rates.join('') },
  ];
  return workbook(sheets, strings);
};
