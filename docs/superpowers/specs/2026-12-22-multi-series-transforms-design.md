# Multi-series transforms and a friendlier formula dialog

## Intent

Compare signals (measured against commanded, sensor against sensor) without
exporting data, and without the result squashing the plot it came from.

## Goals

- Combine transforms: several selected series give one new series.
- Every transform can put its output in a new subplot below the source.
- The Custom Formula dialog makes multi-series formulas easy to write.

## Non-goals

- Results do not follow live data; like today's transforms they are computed once.
- No output to a new figure or split pane. No autocomplete in the formula field.
- No change to the plugin API or to the formula language.

## Approaches

Where separated output goes:

1. New subplot below, same figure (picked by the user): stays with the source
   when saving or exporting, one undo step, same mechanism as FFT.
2. New figure in a split pane: own tab, can be resized or moved, but separate
   from its source.

How Combine is computed: every combine operation is evaluated on the first
selected series' samples through the existing time matching of the formula
engine (ExpressionPoints), so the menu and formulas agree. A second resampler
was rejected: two rules for the same thing would drift apart.

## Behaviour

Combine group in the Transforms menu
- Enabled with two or more selected line/scatter series. One new series.
- Sum, Mean, Minimum, Maximum, Product, Magnitude for two or more.
  A - B, B - A and A / B for exactly two, shown with the series names.
- A is the series selected first. Series are matched by time on A's samples;
  where they do not all overlap the result is a gap.
- "Difference" (neighbouring samples) is labelled "Step Difference". Its
  registry name stays "Diff".

Output choice, for every transform, remembered between runs
- Same plot, New subplot, Replace source. Takes the place of "Overwrite".
- An existing "overwrite" setting becomes Replace source.
- Combine cannot replace a source; with Replace source chosen it adds its
  result to the same plot. FFT always uses a new subplot.
- All results of one action share one new subplot below the plot of the first
  target. One undo step removes it. The source plot is not changed.

Formula dialog
- The figure's series are listed first, by colour and name; a click inserts the
  name at the cursor. s<k>_y is used when a name is missing or ambiguous.
- Starters made from the user's own series.
- A formula that uses y, or names no series, runs on each chosen series. One
  that names series and not y gives one result, on the samples of the first
  series it names; it never replaces a source. The dialog says which before
  Apply.
- A small live plot of the result replaces the number table.
- Function and variable lists start collapsed.
- Existing formulas and presets keep working.

## Left to the builder

Layout details, names in code, test structure.

## Change after the first version: merged times

This replaces "on the first series' samples" above, for Combine and for formulas that name
series and do not use `y`.

- The result has a sample at every time any of the series has one; the others are linearly
  interpolated there. The order of the series does not change the times. The x offset is the
  first series'.
- The same instant stored with two x offsets can differ by a rounding: it is one time.
- A formula that uses `y` keeps the samples of the series it transforms, and so does one that
  computes x.
- Curves whose x is not a time (it decreases) are still paired by position.
- A hole more than 10 times the usual (median) spacing of a series has no value: a gap, not a
  line across missing data. This holds for every formula that reads another series.
