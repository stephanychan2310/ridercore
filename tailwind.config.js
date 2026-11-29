/** Tailwind scans these files and keeps only the classes they use.
 * Themes: every colour scale the page uses is a CSS variable. Dark (default) uses
 * Tailwind's real values; <html class="light"> mirrors each scale (50 <-> 950,
 * 100 <-> 900, ...), so the whole page flips without per-element light classes. */
const colors = require("tailwindcss/colors");
const { screens } = require("tailwindcss/defaultTheme");

const PALETTES = ["zinc", "emerald", "amber", "red", "sky"];
const SHADES = ["50", "100", "200", "300", "400", "500", "600", "700", "800", "900", "950"];

const rgb = (hex) => [1, 3, 5].map((i) => parseInt(hex.slice(i, i + 2), 16)).join(" ");

function scaleVars(mirror) {
  const vars = {};
  for (const p of PALETTES)
    SHADES.forEach((s, i) => (vars[`--${p}-${s}`] = rgb(colors[p][mirror ? SHADES[SHADES.length - 1 - i] : s])));
  return vars;
}

const themed = Object.fromEntries(
  PALETTES.map((p) => [p, Object.fromEntries(SHADES.map((s) => [s, `rgb(var(--${p}-${s}) / <alpha-value>)`]))])
);

module.exports = {
  content: ["./web/index.html", "./web/app.js"],
  // xs (400px) splits very narrow panes (side panels, small phones) from normal phones.
  theme: { screens: { xs: "400px", ...screens }, extend: { colors: themed } },
  plugins: [
    // light:… applies only in light mode. Scales are mirrored there, so
    // light:bg-red-400 paints Tailwind's real red-600.
    ({ addVariant }) => addVariant("light", ":root.light &"),
    ({ addBase }) =>
      addBase({
        ":root": { ...scaleVars(false), "color-scheme": "dark" },
        // Light surfaces: mirroring alone puts cards (900 -> 100) darker than the page
        // (950 -> 50), so they look sunken. Page = zinc-100, cards = white instead.
        ":root.light": {
          ...scaleVars(true),
          "--zinc-950": rgb(colors.zinc[100]),
          "--zinc-900": rgb("#ffffff"),
          "color-scheme": "light",
        },
      }),
  ],
};
