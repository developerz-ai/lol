// lol's look as the framework's roles: ink on paper, grey rules, and no accent hue at all: what can
// be pressed is ink. `defineTheme` measures every pair against WCAG 2.2 AA when this loads.
// The one colour with a meaning of its own, the highlighter, is in `global.scss`. DESIGN.md says why.
import { defineTheme } from '@ultimat3/ui';

// Each system's own face by its name, `system-ui` last: a bare Linux answers that with DejaVu Sans.
const SANS =
  "Inter, -apple-system, BlinkMacSystemFont, 'Segoe UI', Roboto, 'Noto Sans', Ubuntu, Cantarell, system-ui, sans-serif";
const MONO =
  "ui-monospace, 'JetBrains Mono', 'Cascadia Code', 'SF Mono', Menlo, Consolas, 'DejaVu Sans Mono', monospace";

export const brand = defineTheme({
  colors: {
    light: {
      bg: '255 255 255',
      'bg-soft': '242 242 245',
      surface: '248 248 250',
      'surface-raised': '255 255 255',
      fg: '24 24 29',
      'fg-strong': '10 10 14',
      'fg-muted': '89 89 100',
      line: '204 204 213',
      accent: '24 24 29',
      'accent-strong': '58 58 68',
      'accent-fg': '255 255 255',
      success: '20 105 47',
      'success-soft': '229 243 232',
      danger: '179 38 30',
      'danger-soft': '253 233 231',
    },
    dark: {
      bg: '19 19 23',
      'bg-soft': '29 29 35',
      surface: '24 24 29',
      'surface-raised': '34 34 41',
      fg: '236 236 241',
      'fg-strong': '250 250 252',
      'fg-muted': '166 166 179',
      line: '66 66 77',
      accent: '236 236 241',
      'accent-strong': '204 204 214',
      'accent-fg': '19 19 23',
      success: '127 216 143',
      'success-soft': '24 46 32',
      danger: '255 148 139',
      'danger-soft': '58 28 27',
    },
  },
  radius: { sm: '0.1875rem', md: '0.375rem', lg: '0.5rem', xl: '0.75rem' },
  font: { sans: SANS, mono: MONO, data: SANS },
});
