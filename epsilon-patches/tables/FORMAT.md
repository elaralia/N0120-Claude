# The tables of the Physics and Maths apps

`physics/*.txt` and `maths/*.txt` hold every calculation the two apps can do.
Each table is one kind of exam question: the student fills in what the question
gives, and the app works out **every other value it can, in any direction**,
and shows the working. `gen_tables.py` turns the files into C++; `check.sh`
tests them with the app's own solver.

```bash
export ENGINE=/path/to/epsilon/apps/tables   # the folder with engine.cpp
./check.sh physics/16_waves.txt       # check one file
./check.sh -v physics/16_waves.txt    # and see every example worked through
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
- Unit: one from `units.txt`. It sets the unit shown first; the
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

## Maths tables

Files in `maths/` follow the same rules, with these differences.

- **Quantities may be negative** unless marked `+` (lengths, probabilities,
  variances, numbers of terms). Mark those: it removes false second answers.
- `#`: a whole number (terms, trials, successes). A result that isn't whole
  counts as "no possible answer".
- **The only constant is π.** `e`, `g`, `k`, `c`... are ordinary symbols; for
  e^x write `exp(x)`. In mechanics give g a row: `g : gravity, m/s², 9.8`.
- Use `number:` for quantities without a unit; mechanics has the usual units.
  Angles: `°` where questions use degrees, `rad` where they use radians
  (sectors, calculus, complex numbers, polars); in `rad` tables the answers
  come out as multiples of π. The student can switch.
- **Answers are written exactly where possible**: 5√3/2, 2π/3, -7/12, (1+√5)/2.
- `decimals`, on a line of its own near the top of a file, keeps the answers in
  that file as decimals (data, distributions). Those with a unit always are.
- Two answers are shown as "2 or 8", for a square, an abs or two equations that
  meet twice; also when two such choices come together.
- More functions:
  - `sinh cosh tanh asinh acosh atanh`, `fact(n)`, `ceil(x)`;
  - `atan2(y, x)` for arguments and directions in all four quadrants;
  - `nCr(n, r)`, `mod(a, m)`, `gcd(a, b)`, `powmod(a, b, m)` = a^b mod m;
  - `Φ(z)` (normal, P(Z<z)), `invΦ(p)`, `binpdf(k, n, p)`, `bincdf(k, n, p)`,
    `poipdf(k, λ)`, `poicdf(k, λ)`, `tcdf(t, ν)`, `invt(p, ν)`,
    `chicdf(x, ν)`, `invchi(p, ν)`, `fcdf(x, ν1, ν2)`, `invf(p, ν1, ν2)`; the
    inverses take the area to the *left*;
  - `if(a, b, c)`: b when a ≥ 0, otherwise c.
  Only Φ, the hyperbolics and the functions listed further up can be turned
  round exactly; the others are solved numerically when an unknown is inside,
  which works but shows no rearranged formula. `floor`, `ceil`, `mod`, `gcd`
  only work forwards.
- **Values in examples can be exact**: `θ=π/3 => x=5√3/2 r=2/3 y=e^2 z=ln(3)`,
  `D=sqrt(7)+1`.
- Only one or two unknowns at a time are solved for together. For a system with
  three (r, θ and l of a sector from its area and perimeter), add an equation
  without the third (`= P = r*θ + 2*r`), and for simultaneous linear equations
  write out the solution (Cramer's rule).
- **Links** open another part of the app from a topic, for what needs a function
  or a grid typed in. No quantities or equations; the text after `;` is shown
  at the bottom of the list:

```
{Maclaurin, Taylor series}
~ expansion polynomial
@ form Taylor series ; type f(x)
```

  `form` and the name of one of the forms in `apps/algebra/form.cpp`, `test`
  and one of the tests in `apps/hypothesis`, or `algebra` for free input. The
  links are already in `maths/00_links.txt`; don't add any for things it has.

Use the notation of the exam boards' formula booklets, and cover AQA, Edexcel
and OCR (A and MEI). `maths_example.txt` shows most of this.
