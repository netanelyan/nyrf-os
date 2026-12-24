# Facet: nyrf's design language

nyrf's look is its own. It borrows from no other system's visual identity:
no macOS traffic lights or floating dock, no Windows caption buttons, no
VS Code workbench, no copies of other companies' app layouts, colours or
logos. Where a convention is universal (a close button exists, text fields
look editable), we keep the *function* and give it our own *form*.

The source of the form is the nyrf mark - the nested diamond in the top
corner of everything. Its two ideas run through the whole system:

- **The facet.** A corner cut at 45 degrees instead of rounded. Surfaces are
  chamfered rectangles: windows, panels, cards, buttons, fields, tiles. The
  cut is small and exact, never decorative noise.
- **The diamond.** A square turned 45 degrees marks what is *active* or
  *actionable*: window controls, the running-app indicator, list bullets,
  the selection marker, the launcher, progress pips.

## 1. Principles

1. **Quiet surfaces, one bright edge.** Large areas are calm ink; colour lives
   on edges and marks - a 2 px accent line, a diamond, a selected row's left
   bar - not on big fills.
2. **Ink, not glass.** No frosted-glass blur on things that move or redraw
   often. Depth comes from a one-step-lighter surface and a single hard
   1 px edge, plus at most one soft shadow under a window. (Blur is expensive
   on a CPU-drawn 1920x1080 screen; it may stay only on the wallpaper-level
   rail, drawn once and cached.)
3. **Left to right, top to bottom.** Titles are left-aligned, controls sit at
   the right end of their row, navigation lives on the left. No centred
   titles.
4. **Every pixel on purpose.** Integer coordinates, whole-pixel lines, text on
   the baseline grid. A screen should be crisp at 100% and 200%.
5. **Fast first.** A frame of the desktop at 1080p must be composable in a
   few milliseconds on one core: draw only what changed, cache what is
   static (icons, wallpaper, chamfer masks), never blur per frame.

## 2. Tokens

All colours are tokens; code uses the token, not the hex. Dark is the
default; light mirrors it. Existing `ui_palette[UIC_*]` entries map onto
these (Settings' light switch swaps the whole set).

| token | dark | light | use |
|---|---|---|---|
| `ink-0` | `#0d1015` | `#f4f5f7` | the desktop behind everything, deepest panels |
| `ink-1` | `#12161d` | `#ffffff` | window content, editor background |
| `ink-2` | `#181d26` | `#eef0f3` | sidebars, title bars, toolbars |
| `ink-3` | `#202734` | `#e2e6ec` | raised: cards, hovered rows, fields |
| `ink-4` | `#2a3342` | `#d3d9e1` | pressed, selected-inactive |
| `edge` | `#2c3544` | `#cfd5de` | 1 px separators and outlines |
| `text-1` | `#e7ebf2` | `#141922` | primary text |
| `text-2` | `#a2acbd` | `#4a5466` | secondary text |
| `text-3` | `#687387` | `#7d8798` | hints, disabled |
| `facet` (accent) | `#3ad1c4` | `#0e9c90` | the system accent: focus, selection, primary actions |
| `facet-2` | `#9b86ff` | `#6c54e0` | the second accent: Claude, "AI", highlights of the second kind |
| `ember` | `#ff7a59` | `#d8502e` | destructive, close-on-hover, errors |
| `amber` | `#f4c152` | `#b8860b` | warnings, unsaved |
| `leaf` | `#5fd38d` | `#1f9d55` | success, running |

The accent the person picks in Settings replaces `facet`; `facet-2` stays.
The wallpaper defaults to a new Facet wallpaper: ink with a few large,
very low-contrast chamfered planes in `facet`/`facet-2` at 6-10% opacity.

## 3. Shape

- **Chamfer sizes:** windows 10 px, cards/panels 8 px, buttons/fields/tiles
  6 px, chips/pills 4 px, tiny marks 2 px. At 200% scale, double them.
- **Which corners:** windows cut the **top-left and bottom-right** corners
  only (the other two square) - the signature silhouette. Cards, buttons and
  fields cut all four corners. Tiles (app icons) cut all four.
- **Lines:** 1 px `edge` outlines on surfaces that sit on the same ink; the
  focused window gets a 1 px `facet` outline on its cut corners' sides and a
  2 px `facet` line along the top of its title bar.
- **Shadow:** only windows, menus and the launcher: one soft shadow,
  offset 0/6 px, 24 px blur, 35% black - precomputed per size, not per frame.

## 4. Type

- **UI:** Inter (already in the initrd). Sizes: 12 (caption), 13 (body),
  15 (emphasis), 20 (heading), 28 (display). Weights: Regular for body,
  SemiBold for titles and buttons, Light only for display numbers.
- **Code and terminal:** JetBrains Mono (in the initrd for Code).
- Letters never centred in a title bar; never all-caps except tiny labels
  (11 px, +6% tracking) for section headers.

## 5. Components

**Window.** Title bar 34 px, `ink-2`, the window's icon (16 px) at left, the
title in SemiBold 13 next to it, and the controls at the **right**: three
**diamonds** 12 px across, 10 px apart - minimise (an outlined diamond with
a short horizontal bar), maximise (an outlined diamond), close (a filled
diamond). At rest they are `text-3` outlines; hovered, the row shows their
glyphs and the close diamond fills `ember`. Double-click the title bar
maximises. The silhouette is the two-corner chamfer above.

**The Rail** (replaces the dock and the top bar). A vertical strip along the
**left edge** of the screen, 64 px wide, full height, `ink-0` at 92% over the
wallpaper. Top to bottom: the nyrf diamond (opens the launcher), pinned
apps as tiles, a thin separator, other running apps, flexible space, then
the status cluster - network, sound, battery/CPU - as small glyphs, and the
clock as two stacked lines (`14` over `05`, Light 20) with the date below in
caption size. A running app has a small `facet` diamond to the left of its
tile; the focused one's diamond is filled. Hover shows the name in a flag
that sticks out to the right of the rail (a chamfered label). Notifications
slide in from the right edge, not the top.

**Launcher.** Opens from the rail as a full-height panel sliding out to the
right of it (440 px wide, `ink-1`), with a search field at the top, then
"Pinned", "Recent files" and "All apps" sections as a grid of tiles with
labels below; typing filters everything into one ranked list. Esc closes.

**App icons (tiles).** A chamfered square tile (all four corners), filled with
a **flat** two-tone design: a dark base (`ink-3`-ish, tinted by the app's
hue) and one bold geometric glyph in the app's colour, with one secondary
shape in a lighter tint. No gradients, no gloss, no skeuomorphism, no
imitation of any product's logo. Each app has one hue; the set must look
like a family. Third-party services get generic glyphs (Spotify's app: a
speaker cone with a remote's three dots; Claude's: a facet spark - an
eight-pointed asterisk made of thin diamonds in `facet-2` - not Anthropic's
mark).

**Desktop items.** The home screen shows the folders and files that are in
`~/Desktop`, plus fixed items - Home, Documents, Downloads, Music,
Pictures, Projects, and Trash - in a column-first grid from the top-left
corner to the right of the rail: 88x88 cells, a 48 px folder/file icon, the
name below in 12 px (two lines max, ellipsis). Click selects (a chamfered
`facet` 20% fill), double-click opens (folders in Files), drag moves an item
and its position is remembered, rubber-band selection, Delete moves to
Trash, F2 renames, right-click gives New folder / New file / Open in
Terminal / Show in Files / Change wallpaper.

**Folder icon.** A chamfered tab-and-body shape (the tab is a small facet on
the top-left), `facet`-tinted for the fixed folders with a small glyph on the
body (house, document, arrow-down, note, picture, brackets, bin); plain
folders in a neutral steel tint.

**Buttons.** Chamfered 6 px, 30 px tall. Primary: `facet` fill, `ink-0`
text. Secondary: `ink-3` fill, `text-1` text, 1 px `edge`. Quiet: text only,
`facet` colour, a 2 px underline on hover. Destructive: `ember` outline.

**Fields.** Chamfered 6 px, `ink-0` fill, 1 px `edge`; focused: 1 px `facet`
edge and a 2 px `facet` bar on the left inside edge.

**Lists and selection.** Rows 28 px. Hover: `ink-3`. Selected: `ink-4` with a
3 px `facet` bar at the row's left edge and a tiny diamond before the label
in tree views.

**Tabs (where an app needs them).** Not browser/VS Code-style trapezoids:
**chips** in a row - chamfered 4 px, `ink-3`; the active chip has `facet`
text and a 2 px `facet` underline; a dot (diamond) marks unsaved.

**Scrollbars.** 6 px, `text-3` at 40%, a rectangle with 2 px chamfers,
widening to 10 px on hover. No arrows.

**Menus.** `ink-2`, chamfered 8 px, 1 px `edge`, 28 px rows, a diamond
before the checked item, shortcuts right-aligned in `text-3`.

**Progress.** A row of small diamonds filling with `facet`, or a 3 px bar
with a chamfered end.

**Motion.** 120-180 ms, ease-out; windows open by growing from 96% with a
fade; panels slide. Nothing bounces.

## 6. Per-app identity

Each app keeps its function but must not resemble another vendor's product
of the same kind. Concretely:

- **Code**: not a VS Code layout. No activity bar of icons on the left, no
  coloured status bar, no minimap-on-the-right-by-default, no
  "Explorer/Search/Run" sidebar trio. A spine, drawers, chips, a console
  that rises, a margin rail: "Code" below.
- **Store**: not an app-store "Today/Discover" carousel layout: a
  catalogue - a category column, a grid of tiles, a detail sheet that slides
  over from the right.
- **Claude**: not claude.ai's look: conversation column with Claude's turns
  unboxed under a small `facet-2` spark, the person's turns in `ink-3`
  chamfered cards, the composer as a field docked at the bottom with a
  diamond send button, conversations listed in a left drawer.
- **Spotify (remote)**: not Spotify's black-and-green UI: Facet ink, the
  cover art large in a chamfered frame, controls as diamonds, the device
  picker as a sheet. Name it "Spotify Remote" in the launcher.
- **Web, Files, Music, Settings, Monitor, Clock, Weather, Calculator, Text,
  Terminal**: their chrome and icons follow Facet; layouts that mirror
  another OS's app closely (e.g. a calculator laid out exactly like iOS's)
  are reworked.

### Code

Code's window, left to right: the editors, the drawers, the spine.

- **The spine** is a strip 56 px wide down the window's right edge, ink-2
  with the edge on its left. Its top tile (24 px, the folder's initial,
  cut 6 px) lines up with the chips row and opens Quick Open. Under it the
  modes, 52 px each: Files, Find, Run, Claude; at its foot Console and
  Settings. Each is a 6 px diamond with its name under it in 11 px; at rest
  the diamond is a `text-3` outline, under the pointer `text-1` on ink-3,
  open it is filled `facet` and a 3 px bar of `facet` runs down the spine's
  inner edge, towards what it opened. Claude's mark is the spark in
  `facet-2`. Problems are counted on Console in `ember` (or `amber`).
  Why the right: the screen's Rail is on the left already, and a second
  vertical strip beside it is what an activity bar looks like; and code is
  ragged on the right, so what slides out from there covers the space lines
  rarely reach, while the left edge of the text, where the eye returns on
  every line, never moves.
- **Drawers** slide out from the spine (eased out, about 150 ms): the tool
  drawer (Files, Find, Run) and, beside it, the conversation with Claude.
  Each has a 36 px head that lines up with the chips row: its name in
  SemiBold 13, what it is about in `text-3`, its actions as 16 px glyphs at
  the right. The tree's rows are 26 px; a folder has a 4 px diamond,
  outlined while shut, filled `facet` while open; a file a small page in its
  language's hue; the selected row is ink-4 with the 3 px `facet` bar.
  Section names are tiny labels in capitals beside a 3 px diamond.
- **Chips.** Each group's row is 36 px of ink-2 with the edge under it; its
  open files are chips 24 px tall, cut 4 px, ink-3 (outlined in the edge at
  rest), the one in front in `facet` text with a 2 px `facet` line under it
  (`text-3` when the group is not focused). Unsaved is a 3 px `amber`
  diamond; under the pointer it becomes the cross, `ember` when the cross
  itself is under it. At the row's right end, in `text-3` 12 px, where the
  file is - its folder, a 2 px diamond, the symbol at the cursor - then
  split and more as glyphs.
- **The editor** is ink-1 in JetBrains Mono. The gutter has an 18 px margin
  rail at its left: a line with a problem gets a diamond (filled `ember` for
  an error, a 2 px `amber` outline for a warning); the numbers are
  `text-3`; fold marks are 4 px diamonds. The cursor's line is a band of
  ink-2 and a 2 px `facet` bar at the gutter's edge. A problem's range has a
  stitched line under it (3 px dashes, 1 px gaps, 2 px deep), not a wave.
  Selections and matches have 2 px cuts. The scrollbar is Facet's (6 px,
  10 under the pointer, no track) with problems as small diamonds beside
  it. Scrolled, the top gets a 1 px edge, not a shadow.
- **Syntax colours** are Code's own, from the tokens' hues (dark, then
  light): keywords `#3ad1c4`/`#0b877c` (the accent's teal: structure),
  storage `#72a9da`/`#2d64a0`, types `#8ed6a8`/`#1d8248`, functions told
  by brightness `#f1f4f9`/`#0d1118`, strings `#e5bf7a`/`#996100`, numbers
  and constants `#f08fa6`/`#c23a62`, preprocessor a muted `facet-2`
  `#a697ee`/`#6c54e0`, comments slate `#6b7891`/`#7d8798`, text
  `#c5cdd9`/`#2b3340`, operators and punctuation stepped back to
  `#96a1b4`/`#566173`. Bracket pairs go sand, sea, periwinkle.
- **The console** rises over the bottom of the editors as a sheet: the
  edge around it, its top corners cut 8 px, a 36 px head of chips like the
  files' - Problems with its count in `ember`, Output, one per terminal, a
  `+` for another, References when there are some - and its actions at the
  head's right end. Terminals are on their theme's ground (`nyrf`, or a
  light one by day). Problems are 26 px rows: the severity's diamond, the
  line and column in `text-3`, the message.
- **The palette** is a card (ink-2, cut 6 px, the edge, the one shadow, a
  2 px `facet` line along its top) that drops from the chips row at its
  left, 640 px at most. Rows are 28 px; commands have their category in a
  column of tiny capitals, named once where its run starts (Recent, File,
  Edit, Go, View, Console, Run, Claude, Settings); matched letters are
  SemiBold `facet`; keys are plain `text-3` text at the right.
- **Find** is a shelf the editor's width along its bottom, ink-2 with the
  edge above, its field at the left and its toggles at the field's end.
- **The status line** is 24 px of ink-1 with the edge above: `text-3` 12 px
  items, `text-1` with a 1 px line under the pointer; the problems as an
  `ember` diamond and an `amber` outline with counts, Claude as its spark.
- **Claude** is `facet-2` and nothing else is: the ghost text of a
  suggestion is `facet-2` at low contrast with a dotted line under it (its
  further lines marked at the gutter's edge); the conversation's own turns
  are unboxed under a small spark, the person's are ink-3 cards cut at the
  top-left and bottom-right, the composer's send is a diamond, filled once
  there is something to send; an inline edit is a card with a 2 px
  `facet-2` bar down its left.
- **Cards** (dialogs, notifications, popups) are ink-2, cut 6 px, with the
  edge and the one shadow; a dialog has a 2 px line of its severity along
  its top, notifications a 2 px bar of it down their left, and they stack
  up from the status line at the right of the editors.
What each app settled on, where the briefs above were silent:

### Store

- **Column**, 212 px, `ink-2`: tiny-caps group labels (CATALOGUE, YOURS),
  28 px rows with an outlined `text-3` diamond, the selected row `ink-4`
  with the 3 px `facet` bar and a filled diamond; a count right-aligned in
  `text-3`, the number of updates in `amber` behind an amber diamond.
- **Tiles**, min 232 x 128, 12 px apart, `ink-2` with an `edge`, 6 px cuts;
  hovered `ink-3` with the edge in `facet`. State is a pip at the foot:
  outlined `text-3` (not installed), `leaf` (installed), `amber` (newer),
  outlined `facet` (built in). Small buttons are 26 px tall.
- **Section headings** inside a page: a 3 px `facet` diamond, the name in
  11 px caps `text-2`, the count in `text-3`.
- **Sheet**, 460 px, `ink-1`, the two left corners cut 10 px, an `edge`
  down its left with a 40 px `facet` stroke near the top as its one
  bright edge; the page behind dims under `ink-0` at 60%. It slides in
  over 160 ms, eased out. Close is an outlined diamond holding a cross.
- **Progress** is diamonds 8 px across, 11 px apart: 8 on a tile, 12 in a
  list row, 16 in the sheet.

### Claude

- **The spark**: eight thin diamonds from a centre, the four on the axes
  full length, the diagonals 68%; `facet-2`. It turns slowly while a reply
  streams. 16 px over each turn, 28 px in an empty chat and on sign-in.
- **Turns**: Claude's under a 28 px head (spark, "Claude" SemiBold 13, the
  model in `text-3`); the person's in an `ink-3` card cut 8 px, its text
  20 px in from a 2 px accent bar, as wide as the text needs.
- **Thinking**: one quiet line under the head - an outlined diamond (a dot
  in it when open), "What Claude thought" in `text-2`, show/hide in
  `text-3`; open, an `ink-2` card with the text in `text-3` at 13 px.
  While waiting, five pips light in turn in `facet-2`.
- **Composer**: a Facet field the column's width, docked 16 px off the
  foot; chips 30 px, cut 4 px, `ink-3`; send is a 34 px `facet-2` diamond
  with an arrow (outlined in `text-3` while there is nothing to send).
- **Drawer**: 260 px of `ink-2`; day headings in small caps; the panel
  button at the conversation's top left hides it.
- **Markdown** (also Feeds): code in `ink-0` panels cut 8 px, JetBrains
  Mono 13 in 8 px cells; inline code in `facet-2` on a 2 px-cut chip;
  bullets are diamonds in `text-2`; quotes have a `facet-2` bar; links are
  the accent.

### Spotify Remote

- **Deck** at the left, 400 px of `ink-2` (340 in a narrow window): the
  device as a 32 px chip, the cover as large as fits, cut 10 px on all
  four corners with an `edge`; the title SemiBold 20 and the artists
  `text-2` 14 under it, left-aligned. Saving a song is an outlined diamond
  with a plus, filled with the accent once saved - not a heart.
- **Transport**: shuffle and repeat 26 px outlined diamonds, back and on
  38 px, play a 60 px `facet` diamond with the glyph in `ink-0`; a control
  that is on gets an accent tint and outline. Seek and volume are 3 px
  bars, the fill's end cut, a 10 px diamond at it while dragged or hovered.
- **Library**: views as chips (the active one `facet` text and underline);
  rows 48 px, covers 36 px cut 4 (artists 12); the song that plays has the
  3 px accent bar and a diamond where its number was. Headings as in the
  Store. A playlist's header is its cover at 112 px and a small filled
  diamond "Play".
- **Devices** are a 360 px sheet from the right, the playing one `ink-4`
  with the accent bar and a filled diamond.

### Calculator, Files, Settings, About

- **Calculator**: a 200 px `ink-2` tape at the left, newest sum at the
  foot; keys 58 x 44, cut 6, 8 px apart - digits `ink-3`, clear, rub out,
  percent and sign `ink-2` (clear in `ember`), the operators in a row on
  top with the glyph and a 2 px underline in `facet` (the pending one
  tinted and outlined), = a full-width `facet` key along the bottom.
- **Files**: places as 28 px Facet rows in two groups (the home folder's,
  then THIS COMPUTER); crumbs are 28 px chips cut 4, a 2 px diamond between
  them, the current one `ink-4` with the accent underline; grid and list
  a pair of chips; a 44 px details strip at the foot.
- **Settings**: the sections as Facet rows with a diamond each (filled for
  the open one); accent swatches are 24 px diamonds, the chosen one ringed
  by a 32 px outline in `text-1`; then a #rrggbb field.
- **About**: the nyrf mark at 64 px in the accent on an `ink-2` band with
  a 64 px accent stroke under it, everything left-aligned, labels in
  `text-3` at 32 px and values at 132 px.

## 7. Checking

For every screen: screenshot it at 1280x800 and 1920x1080, light and dark;
check alignment to the 4 px grid, contrast (text-1 on ink-1 at least 12:1,
text-2 at least 4.5:1), that nothing is centred that should be left, that
no element could be mistaken for another system's, and that the frame
time does not regress. `icons` in the shell lays every icon out at every
size it is drawn at; `fps` gives the desktop's frame times since it was
last asked.

## 8. Notes from building the shell

Where the sections above were silent, the desktop decided this; keep to it
or change it here.

- **No veils.** Nothing darkens the whole screen behind a panel (launcher,
  Alt+Tab, menus): a veil makes every opening a full-screen frame. Panels
  float on Facet's shadow alone. A sheet inside a window may dim that
  window's content (35% dark, 16% light).
- **Floating cards** (the status panel, the calendar, toasts, menus): ink-2,
  cut 8, a 1 px edge, the one shadow. A toast has a 2 px facet bar inside its
  left edge (amber while an alarm rings) and comes in from the right edge.
- **The rail's details.** Tiles 40 px on a 48 px pitch, closer (down to 34)
  when many run; the running diamond is r=3 at x=4. Hovered: an ink-3 plate,
  cut 6, behind the tile; open (launcher, status, clock): the plate in facet
  at 18%. The name flag is an ink-2 label whose left end is a point (cut to
  half its height), 1 px edge, SemiBold 12.
- **Switch.** The track is a chamfer cut to half its height - a long
  hexagon with pointed ends - ink-4 off, facet on; the thumb a diamond.
  **Check box**: a diamond outline that fills facet with a dark check.
  **Choice**: an outlined diamond with a smaller filled one inside.
- **Sheet.** ink-1, its top-left corner cut 8, a 2 px facet line along the
  top, the title SemiBold 15, close as a diamond button; 180 ms, ease-out.
- **Tiles in panels** (launcher, catalogues): 100 x 92, a 48 px icon, the
  name centred under it (a caption, not a title); chosen: facet at 20% with
  a facet edge.
- **Desktop items.** The selection is facet at 20% with a facet edge at
  43%; names carry a 1 px shadow (black in dark, white in light) so they
  read on any wallpaper. The Trash is Files' own, `~/.trash`.
- **Icon construction.** Tile cut = size x 10/64 (at least 2); ground =
  `#151a23` mixed 14% toward the hue; the quiet shape = ground mixed 38%
  toward the hue; the light shape = the hue mixed 47% toward white; a 1 px
  edge of the hue at 28%. Every coordinate on the 64-unit grid is snapped to
  a whole pixel at the size drawn. Hues: Terminal `#5fd38d`, Web `#3fc8e4`,
  Files `#6ea8ff`, Code `#ff8a4c`, Text `#f2d35b`, Monitor `#b5e05a`,
  Settings `#a6b0c2`, Calculator `#f0a83c`, Weather `#7b9cff`, Music
  `#ff6f9f`, Clock `#ff6b5b`, Feeds `#d08cff`, Viewer `#3fe0c0`, Comet
  `#b0c4ff`, About `facet`, Claude `facet-2`, Store `#ff7ad9`, Spotify
  `#e0b878`, a program without an icon `#8794aa`.
- **Wallpapers** are `facet` (the default), `dawn` (for light), `ember`,
  `tide` and `slate`: a gradient and a few chamfers and diamonds at 4-6%,
  one or two diamond outlines at 14-18%, painted once with spans.
