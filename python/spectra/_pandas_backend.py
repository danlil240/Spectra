"""pandas plotting backend: ``pd.options.plotting.backend = "spectra"``.

pandas calls :func:`plot` for ``df.plot(...)`` / ``series.plot(...)``.  The
kinds line, scatter, bar, barh, hist, box and area are drawn with
``spectra.pyplot``; other kinds raise ``NotImplementedError``.  Returns the
pyplot Axes drawn into (pass ``ax=`` to reuse one).
"""

from __future__ import annotations

import warnings
from typing import Any, List

_warned: set = set()   # options without an effect that were reported
_KINDS = ("line", "scatter", "bar", "barh", "hist", "box", "area")


def _columns(data) -> List[Any]:
    """(name, values) for each numeric column of a DataFrame, or the Series itself."""
    if hasattr(data, "columns"):
        numeric = data.select_dtypes(include="number")
        return [(str(c), numeric[c]) for c in numeric.columns]
    name = getattr(data, "name", None)
    return [("" if name is None else str(name), data)]


def _index_values(index):
    """Index as plot x values: numbers / datetimes as they are, else names."""
    kind = getattr(getattr(index, "dtype", None), "kind", "O")
    if kind in "iufM":
        return index.to_numpy(), None
    names = [str(v) for v in index]
    return list(range(len(names))), names


def plot(data, kind: str = "line", **kwargs):
    from . import pyplot as plt

    if kind not in _KINDS:
        raise NotImplementedError(
            f"not supported yet: kind={kind!r} with the spectra pandas backend "
            f"(supported: {', '.join(_KINDS)})"
        )
    ax = kwargs.pop("ax", None)
    title = kwargs.pop("title", None)
    xlabel = kwargs.pop("xlabel", None)
    ylabel = kwargs.pop("ylabel", None)
    grid = kwargs.pop("grid", None)
    legend = kwargs.pop("legend", True)
    figsize = kwargs.pop("figsize", None)
    label = kwargs.pop("label", None)
    x_col = kwargs.pop("x", None)
    y_col = kwargs.pop("y", None)
    bins = kwargs.pop("bins", 10)
    style = {k: kwargs.pop(k) for k in ("color", "alpha", "linewidth", "lw") if k in kwargs}
    is_frame = hasattr(data, "columns")
    if is_frame and label is not None:
        kwargs["label"] = label   # the column names label its lines
    for option, value in kwargs.items():
        if value is None or value is False or option in _warned:
            continue
        _warned.add(option)
        warnings.warn(f"the spectra pandas backend ignores the option {option!r}",
                      UserWarning, stacklevel=2)

    if ax is None:
        _, ax = plt.subplots(figsize=figsize) if figsize is not None else plt.subplots()

    if kind == "scatter":
        if not is_frame or x_col is None or y_col is None:
            raise ValueError("kind='scatter' needs a DataFrame and x=, y= column names")
        ax.scatter(data[x_col].to_numpy(), data[y_col].to_numpy(), **style)
        xlabel = str(x_col) if xlabel is None else xlabel
        ylabel = str(y_col) if ylabel is None else ylabel
    else:
        frame = data
        index = data.index
        if is_frame and x_col is not None:
            index = data[x_col]
            frame = data.drop(columns=[x_col])
            xlabel = str(x_col) if xlabel is None else xlabel
        if is_frame and y_col is not None:
            frame = frame[[y_col] if isinstance(y_col, (str, int)) else list(y_col)]
        cols = _columns(frame)
        if label is not None and not is_frame:
            cols = [(str(label), cols[0][1])]
        if not cols:
            raise TypeError("no numeric data to plot")
        xs, names = _index_values(index)
        if kind == "hist":
            for name, values in cols:
                ax.hist(values.dropna().to_numpy(), bins=bins,
                        **({"label": name} if legend and name else {}), **style)
        elif kind == "box":
            ax.boxplot([values.dropna().to_numpy() for _, values in cols],
                       labels=[name for name, _ in cols])
        else:
            for name, values in cols:
                label = {"label": name} if legend and name else {}
                ys = values.to_numpy()
                if kind == "line":
                    ax.plot(xs, ys, **label, **style)
                elif kind == "area":
                    ax.fill_between(xs, ys, 0, **label, **style)
                elif kind == "bar":
                    ax.bar(names if names is not None else xs, ys, **label, **style)
                else:
                    ax.barh(names if names is not None else xs, ys, **label, **style)
            if names is not None and kind in ("line", "area"):
                ax.set_xticks(xs, names)

    if title is not None:
        ax.set_title(str(title))
    if xlabel is not None:
        ax.set_xlabel(str(xlabel))
    if ylabel is not None:
        ax.set_ylabel(str(ylabel))
    if grid is not None:
        ax.grid(bool(grid))
    return ax
