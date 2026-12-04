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

theorem leastFrom_congr (P Q : Nat → Prop) [DecidablePred P] [DecidablePred Q] : ∀ (fuel lo : Nat),
    (∀ x, lo ≤ x → x < lo + fuel → (P x ↔ Q x)) → leastFrom P lo fuel = leastFrom Q lo fuel := by
  intro fuel
  induction fuel with
  | zero => intro lo _; rfl
  | succ n ih =>
    intro lo h
    have e := h lo (Nat.le_refl _) (by omega)
    have rest := ih (lo + 1) (fun x h1 h2 => h x (by omega) (by omega))
    simp only [leastFrom]
    by_cases hp : P lo
    · have hq : Q lo := e.1 hp
      simp only [hp, hq, ↓reduceIte]
    · have hq : ¬ Q lo := fun q => hp (e.2 q)
      simp only [hp, hq, ↓reduceIte]
      exact rest

/-- Minimums of conditions that agree on the range are equal. -/
theorem least_congr (lo hi : Nat) (P Q : Nat → Prop) [DecidablePred P] [DecidablePred Q]
    (h : ∀ x, lo ≤ x → x < hi → (P x ↔ Q x)) : least lo hi P = least lo hi Q :=
  leastFrom_congr P Q (hi - lo) lo (fun x h1 h2 => h x h1 (by omega))

/-- A minimum below `hi` satisfies `P`. -/
theorem least_found (lo hi : Nat) (P : Nat → Prop) [DecidablePred P] :
    least lo hi P < hi → P (least lo hi P) := by
  intro h; have := (leastFrom_spec P (hi - lo) lo).2.2.1; unfold least at *; apply this; omega

/-- `s_i`: the element at position `i`, or a default one past the end. -/
def nth {α : Type} [Inhabited α] (s : Array α) (i : Nat) : α := s.getD i default

/-- `⟨ f(k) | k < n ⟩`: the array `f 0, …, f (n - 1)`. -/
def tabulate {α : Type} (n : Nat) (f : Nat → α) : Array α := (Array.range n).map f

@[grind =] theorem size_tabulate {α : Type} (n : Nat) (f : Nat → α) : (tabulate n f).size = n := by
  simp [tabulate]

@[grind =] theorem nth_tabulate {α : Type} [Inhabited α] (n : Nat) (f : Nat → α) (k : Nat) (h : k < n) :
    nth (tabulate n f) k = f k := by
  simp [nth, tabulate, Array.getD, h]

/-! Division (`fact:div`): i = (i mod p) + p⌊i/p⌋, ⌊i/p⌋ ≤ i, and multiplying by p
preserves ≤. -/
theorem mod_add_div (i p : Nat) : i % p + p * (i / p) = i := Nat.mod_add_div i p
theorem div_le_self (i p : Nat) : i / p ≤ i := Nat.div_le_self i p
theorem mul_le_mul_left' {a b : Nat} (p : Nat) (h : a ≤ b) : p * a ≤ p * b := Nat.mul_le_mul_left p h
theorem add_mul_mod (k p t : Nat) : (k + p * t) % p = k % p := Nat.add_mul_mod_self_left k p t
grind_pattern mod_add_div => i / p
grind_pattern div_le_self => i / p
grind_pattern mul_le_mul_left' => p * a, p * b
grind_pattern add_mul_mod => (k + p * t) % p

/-- The puzzle input, one array of characters per non-empty line. -/
def lines (s : String) : List (Array Char) :=
  ((s.splitOn "\n").map (fun l => (l.toList.filter (· != '\r')).toArray)).filter (fun a => a.size ≠ 0)

/-- A string literal, `\texttt{rgb}`, as an array of characters. -/
def str (s : String) : Array Char := ⟨s.toList⟩

/-- `\Concat_{x ∈ S} f(x)`: the arrays `f(x)`, one after another. -/
def concat {α : Type} (l : List (Array α)) : Array α := l.foldl (· ++ ·) #[]

-- Facts about positions that every paper uses: i mod n = i below n, i mod n < n,
-- and s_i (List.getD) in terms of s[i]?.
attribute [grind =] Nat.mod_eq_of_lt List.getD_eq_getElem?_getD
attribute [grind .] Nat.mod_lt

end Jean
