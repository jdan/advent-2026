/-! The Jean prelude: definitions and lemmas that every paper can cite. -/
namespace Jean

/-- Search `fuel` numbers from `lo` for the first one satisfying `P`. -/
def leastFrom (P : Nat → Prop) [DecidablePred P] (lo : Nat) : Nat → Nat
  | 0 => lo
  | n + 1 => if P lo then lo else leastFrom P (lo + 1) n

/-- `min { x ∈ [lo, hi) | P x }`, or `hi` when there is none. -/
def least (lo hi : Nat) (P : Nat → Prop) [DecidablePred P] : Nat :=
  leastFrom P lo (hi - lo)

theorem leastFrom_spec (P : Nat → Prop) [DecidablePred P] : ∀ (fuel lo : Nat),
    lo ≤ leastFrom P lo fuel ∧ leastFrom P lo fuel ≤ lo + fuel ∧
    (leastFrom P lo fuel < lo + fuel → P (leastFrom P lo fuel)) ∧
    ∀ q, lo ≤ q → q < leastFrom P lo fuel → ¬ P q := by
  intro fuel
  induction fuel with
  | zero =>
    intro lo; simp only [leastFrom]
    exact ⟨Nat.le_refl _, by omega, fun h => absurd h (by omega), fun q h1 h2 => absurd h2 (by omega)⟩
  | succ n ih =>
    intro lo
    simp only [leastFrom]
    split
    · rename_i h
      exact ⟨Nat.le_refl _, by omega, fun _ => h, fun q h1 h2 => absurd h2 (by omega)⟩
    · rename_i h
      obtain ⟨a, b, c, d⟩ := ih (lo + 1)
      refine ⟨by omega, by omega, fun e => c (by omega), fun q h1 h2 => ?_⟩
      by_cases e : q = lo
      · exact e ▸ h
      · exact d q (by omega) h2

/-- The minimum lies in `[lo, hi]`. -/
theorem least_le (lo hi : Nat) (P : Nat → Prop) [DecidablePred P] (h : lo ≤ hi) :
    lo ≤ least lo hi P ∧ least lo hi P ≤ hi := by
  have := (leastFrom_spec P (hi - lo) lo); unfold least; omega

/-- Nothing below the minimum satisfies `P`. -/
theorem least_min (lo hi : Nat) (P : Nat → Prop) [DecidablePred P] :
    ∀ q, lo ≤ q → q < least lo hi P → ¬ P q :=
  (leastFrom_spec P (hi - lo) lo).2.2.2

/-- `least_min`, at a given `q`, for the `\Minimality{q}` proof step: Lean finds
`lo`, `hi` and `P` from the hypothesis `q < least lo hi P`. -/
theorem least_min_at {lo hi : Nat} {P : Nat → Prop} [DecidablePred P] (q : Nat)
    (h : q < least lo hi P) (hlo : lo ≤ q := by omega) : ¬ P q :=
  least_min lo hi P q hlo h

/-- A minimum below `hi` satisfies `P`. -/
theorem least_found (lo hi : Nat) (P : Nat → Prop) [DecidablePred P] :
    least lo hi P < hi → P (least lo hi P) := by
  intro h; have := (leastFrom_spec P (hi - lo) lo).2.2.1; unfold least at *; apply this; omega

/-- The puzzle input, one list of characters per non-empty line. -/
def lines (s : String) : List (List Char) :=
  ((s.splitOn "\n").map (fun l => (l.toList.filter (· != '\r')))).filter (· ≠ [])

-- Facts about positions that every paper uses: i mod n = i below n, i mod n < n,
-- and s_i (List.getD) in terms of s[i]?.
attribute [grind =] Nat.mod_eq_of_lt List.getD_eq_getElem?_getD
attribute [grind .] Nat.mod_lt

end Jean
