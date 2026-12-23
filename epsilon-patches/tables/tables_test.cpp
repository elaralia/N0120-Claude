/* Runs the examples in the Physics and Maths tables through the app's own solver, then
 * tries each table with every way of leaving values out: whatever it finds
 * must agree with the example. Built by check.sh. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <initializer_list>

#include "engine.h"

using namespace Tables;

struct Pair {
  int quantity;
  double value;
};
struct Example {
  int table;
  const char* where;
  int given;
  Pair givens[16];
  int expected;
  Pair expecteds[16];
};
#include "tests.inc"

static Node nodes[Solver::k_maxNodes];
static Solver s(nodes, Solver::k_maxNodes);
static int failures;

static const Table* TableAt(int index) {
  for (const Library* l : {&k_physics, &k_maths}) {
    s.setExact(l->exact);
    for (int t = 0; t < l->numberOfTopics; t++) {
      if (index < l->topics[t].numberOfTables) return &l->topics[t].tables[index];
      index -= l->topics[t].numberOfTables;
    }
  }
  return nullptr;
}

/* The slowest solve of each table, for the notes: the calculator solves after
 * every value typed, and is some 20 times slower than a computer. */
static double slowest;
static void Solve() {
  timespec a, b;
  clock_gettime(CLOCK_THREAD_CPUTIME_ID, &a);
  s.solve();
  clock_gettime(CLOCK_THREAD_CPUTIME_ID, &b);
  slowest = fmax(slowest, (b.tv_sec - a.tv_sec) * 1e3 + (b.tv_nsec - a.tv_nsec) / 1e6);
}

static bool Near(double a, double b, double tolerance) {
  return fabs(a - b) <= tolerance * fmax(fabs(a), fabs(b)) + 1e-300;
}

static void Dump() {
  const Table* t = s.table();
  for (int i = 0; i < t->numberOfQuantities; i++) {
    static const char* const states[] = {"-", "given", "prefilled", "found"};
    char v[40], w[40] = "";
    const int unit = t->quantities[i].unit;
    const double shown = Solver::FromSI(t, i, unit, s.value(i));
    if (!s.isExact(i, unit) || !WriteExact(shown, v, sizeof(v))) WriteValue(shown, v, sizeof(v), 5);
    if (s.numberOfSolutions() == 2) {
      WriteValue(Solver::FromSI(t, i, unit, s.value(i, 1)), w, sizeof(w), 5);
    }
    if (s.state(i) == Solver::State::Unknown) strcpy(v, "");
    printf("      %-4s %-12s %s%s%s %s (%s)\n", t->quantities[i].symbol(), t->quantities[i].name(), v,
           w[0] ? " or " : "", w, Solver::UnitOf(t, i, unit).name, states[(int)s.state(i)]);
  }
  if (s.message()) printf("      message: %s\n", s.message());
  if (s.conflict() >= 0) {
    char l[200] = "", r[200] = "";
    s.write(s.equationNode(s.conflict(), false), false, 0, l, sizeof(l));
    s.write(s.equationNode(s.conflict(), true), false, 0, r, sizeof(r));
    printf("      broken: %s = %s\n", l, r);
  }
}

int main(int argc, char** argv) {
  const bool verbose = argc > 1 && strcmp(argv[1], "-v") == 0;
  int last = -1, checked = 0;
  for (const Example& e : k_examples) {
    const Table* t = TableAt(e.table);
    if (!s.load(t)) {
      printf("FAIL %s {%s}: an equation can't be read, or too many\n", e.where, t->name);
      failures++;
      continue;
    }
    for (int i = 0; i < e.given; i++) s.give(e.givens[i].quantity, e.givens[i].value);
    Solve();
    bool ok[2] = {true, s.numberOfSolutions() == 2};
    for (int k = 0; k < 2; k++) {
      for (int i = 0; i < e.expected && ok[k]; i++) {
        const int q = e.expecteds[i].quantity;
        ok[k] = s.state(q) != Solver::State::Unknown && Near(s.value(q, k), e.expecteds[i].value, 0.012);
      }
    }
    // "=> none": it must say that there is no answer.
    if (e.expected == 0) ok[0] = s.message() != nullptr;
    const bool good = ok[0] || ok[1];
    if (!good || (e.expected && s.message()) || verbose) {
      const bool bad = !good || (e.expected && s.message());
      printf("%s %s {%s}\n", bad ? "FAIL" : "ok  ", e.where, t->name);
      Dump();
      if (bad) {
        for (int i = 0; i < e.expected; i++) {
          printf("      expected %s = %g (SI) got %g\n", t->quantities[e.expecteds[i].quantity].symbol(),
                 e.expecteds[i].value, s.value(e.expecteds[i].quantity));
        }
        failures++;
        continue;
      }
      if (verbose) {
        for (int i = 0; i < s.numberOfSteps(); i++) {
          bool rearranged;
          int n = s.stepExpression(i, &rearranged);
          char f[300] = "", v[400] = "";
          s.write(rearranged ? n : s.equationNode(n, false), false, 0, f, sizeof(f));
          s.write(rearranged ? n : s.equationNode(n, false), true, 0, v, sizeof(v));
          printf("      %s = %s = %s\n", t->quantities[s.stepQuantity(i)].symbol(), f, v);
        }
      }
    }
    if (e.table == last || e.expected == 0) continue;
    last = e.table;
    // Everything the example has a value for, from every part of it.
    const int n = t->numberOfQuantities;
    double full[k_maxQuantities];
    bool have[k_maxQuantities];
    const int which = ok[0] ? 0 : 1;
    int count = 0;
    for (int i = 0; i < n; i++) {
      have[i] = s.state(i) != Solver::State::Unknown;
      full[i] = s.value(i, which);
      count += have[i];
      if (!have[i] && !(t->quantities[i].flags & k_optional)) {
        printf("note %s {%s}: %s is not found in the example\n", e.where, t->name, t->quantities[i].symbol());
      }
    }
    srand(1);
    slowest = 0;
    bool reachable[k_maxQuantities] = {};
    int wrong = 0;
    const int trials = n <= 9 ? 1 << n : 700;
    for (int trial = 0; trial < trials && wrong < 3; trial++) {
      unsigned set = n <= 9 ? trial : (rand() ^ rand() << 8) & ((1u << n) - 1);
      s.clear();
      for (int i = 0; i < n; i++) {
        if (t->quantities[i].flags & k_optional) {
          // Left-out parts look the same as unknown ones: keep them.
          if (have[i]) s.give(i, full[i]);
          else s.forget(i);
        } else if ((set >> i & 1) && have[i]) {
          s.give(i, full[i]);
        } else {
          s.forget(i);
        }
      }
      Solve();
      checked++;
      bool match[2] = {true, s.numberOfSolutions() == 2};
      int bad = -1;
      for (int k = 0; k < 2; k++) {
        for (int i = 0; i < n && match[k]; i++) {
          if (s.state(i) != Solver::State::Found || !have[i] || (k_free[e.table] >> i & 1)) continue;
          double biggest = 0;
          for (int j = 0; j < n; j++) {
            if (have[j] && t->quantities[j].group == t->quantities[i].group) biggest = fmax(biggest, fabs(full[j]));
          }
          if (fabs(s.value(i, k) - full[i]) > 1e-5 * fmax(fabs(full[i]), biggest) &&
              !Near(s.value(i, k), full[i], 1e-5)) {
            match[k] = false;
            bad = i;
          }
        }
      }
      // With more than two answers, the one of the example may be another.
      if (!match[0] && !match[1] && !s.hasMoreSolutions()) {
        printf("FAIL %s {%s}: with only", e.where, t->name);
        for (int i = 0; i < n; i++) {
          if ((set >> i & 1) && have[i]) printf(" %s", t->quantities[i].symbol());
        }
        printf(", %s comes out as %g, not %g (SI)\n", t->quantities[bad].symbol(), s.value(bad), full[bad]);
        wrong++;
      } else if (s.message()) {
        printf("FAIL %s {%s}: '%s' with only", e.where, t->name, s.message());
        for (int i = 0; i < n; i++) {
          if ((set >> i & 1) && have[i]) printf(" %s", t->quantities[i].symbol());
        }
        printf("\n");
        if (s.conflict() >= 0) Dump();
        wrong++;
      }
      for (int i = 0; i < n; i++) reachable[i] = reachable[i] || s.state(i) == Solver::State::Found;
    }
    failures += wrong;
    if (slowest > 5) printf("slow %s {%s}: up to %.0f ms\n", e.where, t->name, slowest);
    for (int i = 0; i < n; i++) {
      if (!reachable[i] && have[i] && !(t->quantities[i].flags & k_optional)) {
        printf("note %s {%s}: %s can never be worked out\n", e.where, t->name, t->quantities[i].symbol());
      }
    }
  }
  // Every table must load.
  for (int i = 0; const Table* t = TableAt(i); i++) {
    if (t->isLink()) continue;
    if (!s.load(t)) {
      printf("FAIL {%s}: can't be loaded\n", t->name);
      failures++;
    }
  }
  printf("%d examples, %d part-filled tables: %s\n", (int)(sizeof(k_examples) / sizeof(k_examples[0])), checked,
         failures ? "FAILURES" : "ALL PASS");
  return failures != 0;
}
