# CSV import: an X axis made from several columns

## Intent

Logs often split a time over two columns (ROS exports write `sec` and `nanosec`).
The CSV column picker takes one column or the row number as X, so such a file
cannot be plotted against its time.

## Goals

- "Seconds + fraction...": choose the column of the seconds, the column of the
  fraction and the unit of the fraction.
- "Formula...": any formula over the columns of the file.
- The result behaves as any other X column: sort by X, 3D, subplots, the Data
  panel, reload, saved layouts.

## Non-goals

- No formulas for Y (Transforms > Custom Formula does that after plotting).
- No new formula language, and no functions with a memory (deriv, integ, lowpass):
  they need a time, which X is.
- Opening a file does not choose the pair by itself.

## Approaches

1. The result is one more column of the file's data (chosen). Everything after
   the picker already works with a column.
2. Two lists for seconds and fraction only: simpler, but one case. It is offered
   next to the formula, and writes one.
3. X as a formula that every plotting path evaluates: more code, and each path can
   get it wrong.

## Behaviour

- Both are entries of the X axis list, after "(row index)".
- Seconds + fraction: a pair is recognised by its names (`sec`/`nanosec`,
  `secs`/`nsecs`, `header.stamp.sec`/`header.stamp.nanosec`, `..._us`, `..._ms`).
  The unit follows the name of the fraction, else the size of its values. The
  axis is called "Time (s)", or "Time" with dates.
- Formula: starts with the pair when the file has one, else empty. The names are
  those of Custom Formula (`Temp [degC]` is `Temp_degC`). `col3` is the third
  column when no column has that name; a name that is taken or cannot be written
  is given as `col<N>` in the list of columns. The axis is called as the formula.
- Under the field: the first values, or what is wrong. Plot is disabled then.
- Columns that X is made from are deselected as Y; the user can select them again.
- A formula that reads a date column gives a date axis. Others give numbers.
- An empty cell in any column it reads gives a gap.
- The layout stores the formula: `csv://imu.csv?xformula=sec + nanosec / 1e9#ax`.
- The Data panel lists the result as a column, marked x, and plots further columns
  against it. The same file read again keeps it.

## Limits

A number has about 16 digits, so a Unix time in seconds is exact to 0.24 µs.
`sec - 1767000000 + nanosec / 1e9` keeps the nanoseconds.
