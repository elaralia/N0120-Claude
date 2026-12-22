# The Physics app's tables

`tables/*.txt` hold every calculation the Physics app can do. Each table is one
kind of exam question: the student fills in what the question gives, and the
app works out **every other value it can, in any direction**, and shows the
working. `gen_physics.py` turns the files into C++; `check.sh` tests them with
the app's own solver.

```bash
export ENGINE=/path/to/epsilon/apps/physics   # the folder with engine.cpp
./check.sh tables/30_waves.txt        # check one file
./check.sh -v tables/30_waves.txt     # and see every example worked through
./check.sh                            # everything
```

## Format

```
[Quantum physics]                     <- topic; the tables after it belong to it

{Photoelectric effect}                <- table (one kind of question)
~ threshold frequency stopping potential     <- extra words for the search
f : frequency, THz                    <- symbol : name, unit
λ : wavelength, nm ; wavelength of the light     <- "; " longer description
E : photon, eV ; energy of one photon
Φ : work func., eV ; work function of the metal
f0 : threshold, THz ; threshold frequency
Ek : max. Ek, eV
! No emission: photon E < Φ           <- shown when there is no possible answer
= E = h*f                             <- equations
= c = f*λ
= Φ = h*f0
= Ek = E - Φ
> λ=300 Φ=2.3 => E=4.14 Ek=1.84       <- examples: given => expected
> λ=500nm Φ=4.5 => none               <- "none": there is no answer
```

**Quantities** — `symbol : name, unit, options ; description`
- Symbol: letters (Greek allowed) then letters or digits: `v`, `Ek`, `R1`, `Δp`.
  Case matters. Use the symbols the exam boards use.
- `symbol name` together: **at most 13 characters**; `check.sh` enforces it. The
  description: at most 28 (shown at the bottom when the row is selected; use it
  whenever the short name isn't completely clear).
- Unit: one from `tables/00_units.txt`. It sets the unit shown first; the
  student can switch through the others in the group. Pick the one exam
  questions use (nm for light, °C or K as usual). `group:unit` picks a group
  when a name is in several (`astro:ly`, `length:m`). For no unit leave the
  name empty but keep the comma: `n : refr. index, ` is NOT enough — write
  `n : refr. index, number:`.
  A new group may be defined at the top of your own file (`unit name: a=1, b=1e3`).
- Options, after the unit, comma-separated:
  - a number: a prefilled value, in that unit (`g : gravity, N/kg, 9.81`).
    It is only used when the given values don't decide the quantity.
  - `±`: may be negative (velocities, charges, temperatures in °C are fine
    without it because everything is kept in kelvin). Without it a negative
    result counts as "no possible answer".
  - `?`: may be left out, for the 3rd resistor, 4th reading... Only useful
    inside `sum() par() mean() halfrange() count() max() min()`, which skip
    whatever is left out.
  - `*`: more than one value fits (an angle or its supplement): the check
    then doesn't insist on this one.
- At most 14 quantities; **aim for 4 to 9**, since about 6 fit on the screen.

**Equations** — `= left = right`
- `+ - * / ^ ( )`, always with an explicit `*`. Numbers: `0.5`, `2.9e-3`.
- Functions: sqrt sin cos tan asin acos atan ln log(base 10) exp abs floor,
  and over a list with parts left out: sum par(allel resistors) mean
  halfrange count max min.
- Everything is in **SI units and radians** inside equations; units are
  converted outside. Temperatures are in kelvin.
- Constants (unless the table has a quantity with that symbol): π, c 3.00e8,
  h 6.63e-34, e 1.60e-19, me, mp, mn, mα (alpha particle's mass), ε0, μ0,
  G, NA, R 8.31, k 1.38e-23, σ 5.67e-8, u 1.661e-27, g 9.81, W 2.90e-3 (Wien),
  I0 1.0e-12.
- **The first equation is shown under the table's name** in the list, so put
  the key one first, in the form students know.
- At most 24 equations.

**How it solves.** Repeatedly: an equation with one unknown gives it (rearranged
exactly if the unknown is in it once, else numerically); then pairs of
equations with the same two unknowns. So:
- Add the equations that connect the quantities *directly*, even if they
  follow from others (SUVAT has all five), so that any sensible set of givens
  is enough and the working is short.
- Every equation must be exactly consistent with the others: the checker
  leaves values out in every way and compares.
- Don't hide quantities a question might ask for: if a question asks for
  area and gives diameter, have both.
- It handles two answers by itself ("17.4 or -17.4").

**Examples** — `> given => expected`, values in the unit named in the table, or
with one from its group (`λ=500nm`). Expected values are compared to 1.2 %.
- Every table needs at least two, with different givens, one of them
  "backwards". Base them on real exam-style questions.
- **Work the expected values out independently** (by hand or a few lines of
  Python), never by copying what the solver prints; the point is to catch
  wrong equations.

`check.sh` also prints `note` lines: a quantity the example doesn't reach, or
that can never be worked out. Fix those unless it is right (`floor` for the
greatest order of a diffraction grating only works one way).

## Style
- A table is a *question type*, named as a student would look for it:
  "Banked track", "Resistors in parallel", "Carbon dating". At most 26
  characters.
- Order rows as a student fills them in: usual givens first, answers after.
- Prefer several clear tables to one enormous one, but do include multi-step
  ones for the standard long questions.
- British spelling and A-level terms and symbols.
