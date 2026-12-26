# Epsilon 25.2.0 userland for N0120-Claude

A patch for NumWorks' Epsilon 25.2.0 **userland** (the open-source half of
the firmware; the kernel is closed and stays the official one). It changes
these things:

1. **Installed apps survive a reset.** Stock Epsilon deletes external apps
   whenever it boots after anything but a crash (reset pin, power loss, the
   bootloader). The patch removes that call from `rt0.cpp`. **Settings >
   Reset calculator** still deletes them, and exam mode still hides them.
   An unofficial userland can't start exam mode at all, so exams are not
   affected.
2. **Bigger text, in both sizes.** Small text goes from 7x14 to 11x24
   pixels and large text from 10x18 to 16x30, so large text is still clearly
   larger than small. Both use Epsilon's large typeface, rasterized at 19 pt
   and 25 pt into a cell narrower than the typeface's natural advance; the
   rasterizer (`shared/kandinsky/fonts/rasterizer.c`) shifts each glyph left
   to stay centred and tightens the spacing to match, so letters don't sit
   too far apart. To make room:
   - title bars, button rows and small table cells grow to fit the taller
     small text;
   - the home screen keeps its 3 columns, with the app names in a third
     font, the stock 7x14 small font (`HomeFont`, rasterized only for
     this), drawn glyph by glyph in `apps/home/app_cell.cpp`; ≠ is added
     to the font's code points;
   - a text area holds at most 1900 characters on a line (was 3000), so a
     full line still fits in Epsilon's 16-bit coordinates.
   External apps get the 11x24 font when they ask for small text; the Claude
   app measures the font and copes.
3. **Distributions: intervals with one bound fixed.** In
   P(a ≤ X ≤ b) = p, typing p used to always give an interval centred on the
   mean. Now, if you typed a or b first, that bound stays where it is and
   the other one is solved: type a = 10, then p = 0.9, and b is the value
   with P(10 ≤ X ≤ b) = 0.9. The bound you typed last is the one kept. With
   no bound typed, p gives the central interval as before (equal tails;
   this now also works for non-symmetric distributions such as χ², F and
   exponential). Picking the interval type again from the menu on the left
   goes back to the central interval. If p is more than the fixed bound
   allows, the other bound becomes ∞ and p shows the most it can be.
4. **Results from the Claude app.** In the Claude app's Calculator mode,
   Claude lists the calculations it used as `C` lines, any graphs as `G`
   lines and any equations or systems as `E` lines, with the question (`Q`)
   and its worked answer (`T` lines). The app keeps them in a block in its RAM
   (`shared/n0120_handoff.h`); when you leave the app, with Back or Home,
   the userland copies the block out before that RAM is reused
   (`apps/n0120_handoff.cpp`, called from `switchToExternalApp` and, for
   Home, from Poincare's pool rollback). Graphs are added to Grapher at once
   and calculations are run in Calculation the next time it opens, exactly
   as if they had been typed; lines Epsilon can't parse or plot are
   skipped. `E` lines replace the equation list in Equations. The question
   and answer appear in Notes (Shift then Ans) as "Claude: last answer", so
   the steps stay readable while you follow them in the other apps. Other
   apps can use the same block.
5. **Home screen order for A-level Maths and Further Maths.** Calculation,
   Grapher, Equations, Distributions, Claude, Maths, Physics, Statistics,
   Inference, Regression, Sequences, Photos, xkcd, Python, Finance,
   Elements, then Settings last. External apps are placed by name
   (`apps/home/controller.cpp`); an app that isn't installed is left out,
   and any other app goes after the listed ones, before Settings. The **0**
   key still jumps to the last icon (Settings).
6. **No language and country screens.** The calculator starts straight on
   the home screen, set to English and United Kingdom
   (`apps_container_launch_on_boarding.cpp`). Both can still be changed in
   Settings, but go back to English / United Kingdom at every restart.

7. **Grapher: any curve in x and y, and Argand diagrams.**
   - Equations such as x³+y³=6xy or sin(x)=cos(y) are drawn as implicit
     curves, not only the conics Epsilon already knew. The curve is found
     cell by cell on a small pixel grid where the sign of lhs − rhs
     changes (cells where it jumps across an asymptote are left out).
   - Inequations such as x²+y³<4 or sin(x)>cos(y) shade their region, with
     a dashed edge for < and >.
   - **Argand diagrams.** An equation or inequation in z alone (no x or
     y) is a locus in the complex plane, drawn with the real part across
     and the imaginary part up, labelled Re and Im: |z−2−i|=3,
     arg(z−1)=π/4, |z−i|=|z+1|, |z|<2, im(z)≥1, re(z)+im(z)=1... Where
     the equation isn't real-valued, such as z³=8 or z²+2z+5=0, its
     solutions are drawn as dots. z is always the variable here, even if
     a value is stored in z.
   - **Trace:** the cursor follows an implicit curve with Left and Right,
     going on round closed curves; Up and Down move between curves.
   - **Find > Intersection** works between an implicit curve and any other
     curve (or another implicit curve), found numerically in the visible
     window. The other calculations (zeros, extrema, integral...) aren't
     offered for implicit curves.
   - The automatic zoom fits implicit curves and Argand roots in
     −6..6 or so.
8. **Equations: any system.** When Epsilon can't solve a system exactly
   (anything non-linear, such as x²+y²=25 and y=x+1), it now solves it
   numerically: up to 3 unknowns, by Gauss-Newton from a grid of starting
   points with every unknown in −10..10, and lists every solution it finds.
   The screen says the results are numerical and that more may exist, and
   the **Search interval** button above them changes the range searched
   (as for a single equation solved numerically).
   - **Complex roots** are listed even when the complex format setting is
     Real: x²+1=0 gives x = −i and x = i (shown as a + bi).
   - **A shared list of solutions.** When there are 2 or more solutions
     (exact, numerical or a system's), their values are stored in the list
     `sol`, so `sol(1)`, `sum(sol)` and so on work in Calculation, Grapher
     and elsewhere. With one solution or none, `sol` is deleted.
9. **Notes: a formula sheet on Shift then Ans.** In any app, press Shift
   then Ans to open the notes and the same again (or Back at the top) to
   close them. Menus cover Pure maths, Mechanics, Statistics (with the
   Edexcel large data set: stations, variables, units, the Beaufort scale
   and exam tips, plus notes on the other boards), Further maths and
   Physics (Statistics > Distributions includes the central limit theorem).
   Up/Down move, OK or Right opens and pages down, Back or Left
   goes up. The text lives in `notes/notes.txt` (`#` headings make the
   menus); `build.sh` turns it into `apps/n0120_notes_data.cpp` with
   `notes/gen_notes.py`, which stops on any character the calculator font
   doesn't have, so edit it and rebuild.
   Notes don't open in exam mode.
10. **Maths: A level Maths and Further Maths in one app** (`apps/maths/`),
    made like Physics (14): topics, type-to-search, and tables where you
    fill in what the question gives. 945 tables in
    30 topics, for AQA, OCR and Edexcel, with Further Maths marked FM.
    - **Exact answers.** Values without a unit are shown as fractions,
      surds and multiples of π, with the decimal at the bottom and in the
      working.
    - **Links.** Some lines of the lists open a part of the app where a
      function, an equation or a grid is typed instead: the fill-in forms
      (matrices, series, differential equations, recurrences, networks,
      linear programming...), and the hypothesis tests (13).
    - **Free algebra.** Start typing with x,n,t, the toolbox, − or . on the
      list of topics (or open "Simplify, factorise, solve") to type any
      expression, as described next.
    - In exam mode only the hypothesis tests are left.

    **The CAS** (`apps/algebra/`). Type an expression or an equation and press
    EXE. Depending on what you type it lists: the simplified and expanded
    forms; factorised (over the rationals, then with surds); partial
    fractions and their integral (linear, repeated and one quadratic
    factor); completed square and turning point; exact roots (or numerical
    ones); the integral and derivative; prime factors of a number; and, for
    an equation in several letters, each letter made the subject
    (v²=u²+2as, F=GMm/r², T=2π√(l/g) and so on). OK on a result copies it
    back into the input. Every letter is a variable, so units need their
    `_` prefix here. The polynomial and partial-fraction work is exact
    rational arithmetic in `apps/algebra/rat_poly.cpp`; the rest uses
    Poincare.
    **Integrals of any function of one letter** (`Integ` in
    `apps/algebra/cas.cpp`) are found by: a table of standard integrals of
    ax+b (powers, e, sin, cos, sec², sec, cosec, tan, cot, sec·tan, sinⁿ,
    cosⁿ, ln, arctan, arcsin...), partial fractions, e^(ax)·sin/cos(bx),
    1/√(quadratic) and √(quadratic) (arcsin or ln forms), sin²ᵐcos²ⁿ via
    double angles, substitution (u = g(x) when the rest is a multiple of
    g′(x), including u = eˣ, ln x and √(ax+b)), integration by parts
    (polynomial × e/sin/cos, and ln or inverse trig), and t = tan(x/2) for
    rational functions of sin and cos, e.g. 5/(3+cos x) gives
    (5/√2)·arctan(tan(x/2)/√2). Every answer is checked by differentiating
    it numerically at a dozen points before it is shown, so a wrong one is
    never displayed; integrals with no elementary answer (e^(−x²), sin x/x)
    show none. It can't be opened in exam mode, as calculators with a CAS
    aren't allowed in UK exams.

    **Forms** (`apps/algebra/form.cpp`, worked out in
    `apps/algebra/further.inc`) have the usual values already there (from 0
    to 2π, 4 strips...). Type over a value to replace it, **OK** edits it,
    **EXE** or the arrows go to the next, backspace clears it, and
    **Calculate** at the bottom gives the results; **Back** returns to the
    form with its values.
    - **Networks** need each distance once: the other half fills itself in.
    - **Linear programming** takes the constraints and the objective as in
      the question, and adds the slack variables itself.
    - **Critical path** takes each activity's duration and the letters of
      those it comes after.

    The same questions can be typed as free algebra, in the formats below:
    y'' or y', u(n+1), a sum, a matrix, or conditions after a comma say
    which kind it is.
    Each reads the input as text, so y'' and u(n+1) can be rewritten
    before parsing; conditions follow the main input after commas. Trig
    in the answers is in radians whatever the angle setting.
    - **Differential equations.** Type ' with the " key.
      Second order with constant coefficients: auxiliary equation and its
      roots, complementary function, particular integral (undetermined
      coefficients for P(x)e^(λx) and k sin/cos(ωx), with the extra x
      when it resonates; variation of parameters with the integrator for
      anything else, e.g. tan x), general solution, and the particular
      solution from y(a)=b, y'(a)=c. First order: linear by integrating
      factor, or separable (both sides integrated, then made explicit,
      keeping the branch through the given point). Every particular
      integral and general solution is checked by substituting it back.
    - **Series and limits.** f(x): Maclaurin series to the 5th power and
      the limits at 0 (when f(0) is undefined) and ∞. f(x), a: Taylor
      series about a and the limit at a, one-sided when they differ.
      Limits are numerical (Richardson extrapolation) and shown exactly
      when they are a fraction, a multiple of π or π², a root, e or a
      power of e, else as decimals.
    - **Sums and recurrences.** Σ from the toolbox: Poincare's closed form,
      the method of differences for rational terms whose partial fractions
      telescope (Σ 1/(r(r+2)) = (3n²+5n)/(4(n+1)(n+2))), and sums to
      infinity, numerically extrapolated if need be (Σ 1/r² = π²/6).
      Recurrences u(n+1)=..., up to order 3 with constant coefficients and
      polynomial or kⁿ terms: characteristic equation, general solution,
      and u(n) from the initial values (Fibonacci gives Binet's formula).
    - **Matrices.** Determinant, inverse, characteristic equation,
      eigenvalues (exact for rational and quadratic surds), eigenvectors,
      M = PDP⁻¹ and Mⁿ when diagonalisable over the rationals, and for a
      2×2 the invariant lines (y = mx, families y = mx + c) and the line
      of invariant points.
    - **Solve with conditions.** An equation and conditions such as x>0,
      0<x<2π or integer. Roots are found numerically in the range and
      shown exactly where recognised (sin x = 1/2, 0<x<2π gives π/6 and
      5π/6). With x, y and integer: linear Diophantine equations in full
      (x = 14+5t, y = −7−3t), Pell's equation x² − Dy² = 1 (smallest
      solution and all of them), and otherwise a search over −40..40 (or
      the given bounds).
    - **Numerical methods.** f, x0: Newton–Raphson with f' and each
      iterate. x = g(x), x0: fixed-point iteration (and whether it
      converges). f, a, b: the sign-change check, then the root by
      bisection. ∫ from the toolbox with a number of strips n after a
      comma: trapezium, mid-ordinate and Simpson's rules, the exact value
      and the trapezium rule's percentage error.
    - **Decision.** A matrix from the toolbox, rows and columns lettered
      A, B, .... As a distance matrix (0 = no edge): Prim and Kruskal
      (with the order edges are added or rejected), Dijkstra from A (or
      from the letter after a comma), Floyd's shortest distances, route
      inspection (the best pairing of odd vertices and the route length)
      and travelling-salesperson bounds (nearest neighbour, and the lower
      bound from deleting each vertex). Then after a comma: assign
      (the optimal allocation, by checking every one, up to 8×8, padded
      with a dummy if not square; assign, max to maximise), simplex (a
      tableau with the objective row last and the RHS column last; each
      pivot and the optimum), game (play-safe strategies, stable
      solutions, and mixed strategies with the value of the game by
      linear programming), flow (a capacity matrix from the first vertex
      to the last: maximum flow, flow on each arc and the minimum cut)
      or cpa (critical path analysis: durations on the diagonal and a
      non-zero entry in row i, column j when activity j must finish
      before activity i starts; gives the project time, earliest and
      latest start and finish times, total float, critical activities
      and paths, and the lower bound for the number of workers).

11. **Distributions: negative binomial.** X is the number of trials
    needed for r successes, each with probability p: x = r, r+1, ... and
    P(X = x) = C(x−1, r−1) pʳ (1−p)ˣ⁻ʳ (with r = 1 it is the geometric
    distribution). It is listed under Binomial (the list order is mapped
    in `distribution_controller.cpp`; the other distributions keep
    Epsilon's order). The list now uses small text
    so that names such as Hypergeometric fit with the bigger font.

12. **Grapher draws in 3D when it needs to** (`apps/graph3d/`). Type these
    in the list like anything else, and "Plot graph" opens the 3D view.
    - An equation with z and x or y is a **surface**: z = f(x,y); a plane,
      x+2y+3z = 6; or anything with only z and z² in it, such as the sphere
      x²+y²+z² = 9 or a hyperboloid. An expression in x and y gets z= put
      in front of it.
    - An integral from the toolbox (Calculus > Integral), ∫ from a to b of
      f(x) dx, is the **solid of revolution** made by turning y = f(x),
      a ≤ x ≤ b, about the x-axis. A function of y alone (∫ g(y) dx, or dy)
      turns x = g(y) about the y-axis, drawn upright. Its volume π∫f² is
      shown, exactly when the CAS finds an antiderivative (∫₀² x² dx gives
      V = 32π/5 ≈ 20.1062) and numerically (Simpson's rule) otherwise; the
      exact value is only shown if it agrees with the numerical one.
    - In the 3D view: arrows turn it, + and − zoom, × and ÷ widen or narrow
      the x, y range, OK switches between shaded with mesh, shaded, and
      mesh only, 0 resets the view, Back returns to the list. With 2D graphs
      in the list as well, 2 shows those.
    - Up to 3 surfaces at once; a sphere counts as 2. Rows switched off in
      their options are left out. Closed surfaces set their own range.
    - Equations in z alone are still Argand diagrams (7).
    - It is an app of its own, without an icon, because it and Grapher do
      not fit in the memory for apps together: Grapher opens it
      (`AppsContainer::openAppLater`). Faces are drawn back to front on a
      23 × 23 grid whose edge points move in to where the surface ends.

13. **Hypothesis tests** (`apps/hypothesis/`), in the Maths app and allowed
    in exam mode. Choose the test, then H1 (<, > or ≠), then the parameters; "Do the
    test" lists the whole answer, one step per row:
    - **Binomial (B(n, p)) and Poisson (Po(λ)):** H0 and H1, the test
      statistic's distribution under H0, the significance level (halved
      in each tail for two-tailed tests), the critical region, found
      exactly from the cumulative probabilities, its actual significance
      level, and when x is given P(X ≥ x) or P(X ≤ x) against the level,
      whether x is in the critical region, and the conclusion in words
      ("Do not reject H0. There is insufficient evidence at the 5% level
      to suggest that p > 0.3."). Leave x empty to find only the critical
      region. α is typed as 0.05 or 5.
    - **Geometric (Further Stats):** the number of trials up to the first
      success; tested the same way as binomial, where p < p0 makes large
      values of X likely.
    - **Normal mean (z test, σ known):** X̄ ~ N(μ0, σ^2/n), the critical
      value and the critical region for x̄, z for the observed mean, its
      p-value and the conclusion.
    - **Central limit theorem:** X̄ ≈ N(μ, σ^2/n) and ΣX ≈ N(nμ, nσ^2),
      the standard error, and P(X̄ < a), P(X̄ > b) and P(a < X̄ < b), with
      a note when n < 30.
    - **Correlation (PMCC):** H0: ρ = 0 against ρ <, > or ≠ 0, the
      critical value of r for n pairs (from the t distribution, so it
      matches the tables: n = 20 at 5% one-tailed gives 0.3783), whether
      r is in the critical region and the conclusion. The same tables are
      not used for Spearman's coefficient; the app says so.
    - **Type II errors and power:** for binomial, Poisson, geometric and
      normal tests, enter the true value of the parameter to get
      P(Type II error) and the power of the test.

    Epsilon's own Inference app still does z and t tests, confidence
    intervals and χ² tests; this app adds what it lacks for A level:
    exact critical regions for discrete distributions, the critical region
    for x̄, worded conclusions, PMCC critical values, power, and the CLT.

`epsilon-25.2.0-n0120-claude.patch` is the change, against `d49cc1d1f`
("build: version 25.2.0") on the `version-25` branch of
[numworks/epsilon](https://github.com/numworks/epsilon). Epsilon is NumWorks'
code, so this directory has the patch and a build script, no binaries.
14. **Physics: every A-level calculation as a table** (`apps/physics/`; the
    shared part is `apps/tables/`).
    772 tables in 39 topics; hidden in exam mode. Topics cover AQA, OCR and Edexcel, with the AQA
    options (astrophysics, medical, engineering, turning points,
    electronics). Type letters on any list to search all the tables; no
    Alpha needed.
    - **Fill in what the question gives.** Everything that follows from it
      appears in blue straight away, whichever way round the equations have
      to be used. Grey values are prefilled (g, the Earth's mass, the speed
      of light in air...); type over them if the question says otherwise.
      If the given values contradict one, it is worked out instead and turns
      orange; to find a particular grey value, clear it first.
    - **Left and Right change the unit** of the selected row: nm, μm, m;
      eV, MeV, J... A typed number stays as typed, a calculated one is
      converted.
    - **OK on a blue value**, or the bar at the bottom, shows the working:
      the equation rearranged, the numbers put in, the answer in SI and in
      the unit chosen. When two answers fit, both are given; Left and Right
      switch the working between them.
    - Backspace clears a row, and Shift then Backspace the whole table. A red
      line says when values don't fit together or nothing is possible (no
      photoelectric emission, total internal reflection...).
    - Constants are those of the AQA data sheet (h = 6.63×10⁻³⁴, c =
      3.00×10⁸, e = 1.60×10⁻¹⁹, 1 u = 931.5 MeV), so that answers match mark
      schemes.

    The tables of both apps are text files, in [`tables/physics/`](tables/physics/)
    and [`tables/maths/`](tables/maths/); their format is in
    [`tables/FORMAT.md`](tables/FORMAT.md). `gen_tables.py` turns them into
    `apps/tables/data.cpp` (run it after a change, then rebuild), and
    `check.sh` solves every example in them, and every table again with
    values left out in every way, with the apps' own solver
    (`apps/tables/engine.cpp`).

    The fonts gain ⁰¹³⁴⁵⁶⁷⁸⁹⁻ (drawn from the smaller digits by the
    rasteriser), ², Φ, φ, τ, ▸ and ◂.

15. **Settings: shut down or restart** (Settings → Power options). Both use
    the kernel's own calls instead of a crash. **Shut down** puts the chip in
    standby, where only the on/off key is powered; that key starts the
    calculator again at the bootloader. **Restart** goes straight there. Both
    clear Epsilon's memory (graphs, lists, scripts), as any reset does;
    installed apps stay. Pop-ups are also larger, to fit the bigger text.
    **Update mode** restarts into the bootloader's DFU
    (`Ion::Reset::coreWithRequest`). On 26 December 2026 that same restart,
    asked for over USB, left the calculator on a black screen with a red LED
    until it was reset at the back (bootloader without start-up requests).
    **Restart** ends in the same reset: avoid both until the bootloader is
    one from 26 December 2026 or later, which should prevent it
    ([CHANGES.md](../bootloader-patches/CHANGES.md), "Start address").
16. **No flicker in Maths and Physics.** They draw into memory, a strip at
    a time, and only finished strips go to the display
    (`apps/shared/strips.h`).

## Build

```bash
./build.sh
```

This clones Epsilon, applies the patch and builds `out/userland-A.dfu` and
`out/userland-B.dfu`, one for each external-flash slot. `BIG_TEXT=0
./build.sh` builds it with the stock fonts and layouts (everything else is kept). It needs git, make, gcc,
pkg-config, the freetype/png/jpeg development packages, arm-none-eabi-gcc
and python3; the Python packages go in a venv in `.venv/`.

Installed apps are linked to fixed addresses: `0x90280000` (slot A) or
`0x90680000` (slot B) in flash, and `0x24016000` in RAM. They stay the same
from one build to the next, so installed apps survive an update; the linker
script (`userland_shared.ld`) stops the build if Epsilon ever grows into
them. Apps get 132 KB of RAM (150 KB on the official userland).

## Flash

Each file only writes its own slot's userland and that slot's settings
sector; the kernel and bootloader are left alone. Both slots hold Epsilon
25.2.0 after `tools/flash_epsilon.sh`, so flash both. In LibreCalc's normal
DFU mode (external flash):

```bash
dfu-util -a 0 -D out/userland-A.dfu
```

```bash
dfu-util -a 0 -D out/userland-B.dfu
```

If slot A holds LibreCalc, only flash slot B. Apps are kept, unless they were installed by a build from
before 22 December 2026 (other addresses): then reinstall them once with
`make run` in `numworks-app/`. Some settings may go back to their defaults.

## If it doesn't boot

This hasn't been tried on hardware yet. NumWorks' own way to run a custom
userland is to start it from the running official firmware, which then
returns to the official one at the next reset. Here LibreCalc starts the
slot directly, and it isn't known whether the official kernel accepts an
unsigned userland when started that way.

If the calculator doesn't come up, hold **6** while it restarts (press the
reset button, or disconnect power) to get LibreCalc's recovery DFU, or use
its normal DFU, and write the official external flash back:

```bash
python3 tools/prepare_flash.py /path/to/n0120-25-2-0-316-43f67db.dfu flash/
```

```bash
dfu-util -a 0 -D flash/epsilon25_external.dfu
```
