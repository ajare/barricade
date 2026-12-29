#pragma once

/// \file
/// \brief Character attributes: the seven core capabilities (SIM-030).
///
/// \par What this is
/// The enduring-capability layer of an agent: \c AttributeKind names the
/// seven core attributes (bravery, intelligence, awareness, strength,
/// agility, stealth, leadership), \c AttributeSet holds one validated
/// value per attribute on the specification's 0--100 scale, and
/// \c attributeFraction is the single rule converting the scale to a
/// [0, 1] fraction. The module is pure data — no \c WorldState, no entt,
/// no behaviour — so it is reusable by every agent kind (characters now,
/// threats from SIM-039) and by tooling. See
/// docs/systems/attributes.md for the full discussion.
///
/// \par Definition-side data
/// Attributes are authored content: they fill \c CharacterProperties
/// inside \c CharacterDefinition (SIM-010's placeholder, named for exactly
/// this ticket). Runtime state references the definition by id and never
/// copies attribute data — the SIM-010 definition/runtime split is
/// inherited structurally, and there is nothing to drift. Whether
/// attributes ever change during a scenario (the plan's open question on
/// character progression) stays open; the authored set is the baseline and
/// a progression ticket would add a runtime overlay.
///
/// \par The validate-once invariant
/// The only ways to obtain an \c AttributeSet are \c tryCreate (which
/// rejects any value outside [0, 100], all-or-nothing) and \c neutral()
/// (all-50, valid by construction); the default constructor is private.
/// Every instance in existence therefore holds seven in-range values, and
/// downstream consumers (SIM-033/036/039) may trust the invariant without
/// re-validating — the \c RoomDefinition posture: invalid data is
/// unconstructable, not merely discouraged.
///
/// \par The scale and the posture
/// Values are **relative capabilities, not direct probabilities** (the
/// ticket's third detail): \c attributeFraction converts units —
/// 0→0.0, 100→1.0 — and nothing reads a fraction as a likelihood (SIM-022
/// §3.9's attribute posture). Domain mappings (which attribute influences
/// which system's calculations) are SIM-036's: this module ships the data
/// and the one scale rule, not the effects, so no attribute can become a
/// universal performance bonus by accident.
///
/// \par Closed vocabulary
/// \c AttributeKind is closed and append-only, with the
/// \c ObjectiveType/\c ActionKind completeness discipline: a \c kCount
/// sentinel, \c kAllAttributes in declaration order, and \c static_asserts
/// catching any omission at compile time. Adding an eighth attribute later
/// is a one-line enum change; the validation loop and the test battery
/// iterate \c kAllAttributes, so coverage follows automatically.

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <optional>
#include <utility>

namespace barricade {

// ---------------------------------------------------------------------------
// The attribute kinds
// ---------------------------------------------------------------------------

/// \brief The seven core attributes, in authored order.
///
/// Each attribute is a relative capability on the 0--100 scale. The
/// per-kind comments record which milestone reads which attribute —
/// documentation of intent, not wiring: SIM-036 owns the mappings
/// (shipped — the consumer sites and the recorded-not-built halves live
/// in docs/systems/attribute-modifiers.md).
/// Closed and append-only: \c kCount is a sentinel, \c kAllAttributes
/// lists every kind in declaration order, and the \c static_assert below
/// catches any omission at compile time.
enum class AttributeKind : std::uint8_t {
  kBravery,      ///< Nerve under threat (SIM-033's fear resistance).
  kIntelligence, ///< Problem-solving quality (SIM-036: planning,
                 ///<   not specialised skill success).
  kAwareness,    ///< Observant perception (SIM-036: detection
                 ///<   calculations).
  kStrength,     ///< Physical power (SIM-036: feasibility and exertion).
  kAgility,      ///< Movement and evasion (SIM-036).
  kStealth,      ///< Noise and visibility (SIM-036).
  kLeadership,   ///< Social influence and coordination (SIM-035/050).
  kCount,        ///< Sentinel: never a real attribute; keeps the
                 ///< completeness static_assert compile-checked.
};

/// \brief Every attribute kind, in enum declaration order.
inline constexpr AttributeKind kAllAttributes[] = {
    AttributeKind::kBravery, AttributeKind::kIntelligence,
    AttributeKind::kAwareness, AttributeKind::kStrength,
    AttributeKind::kAgility, AttributeKind::kStealth,
    AttributeKind::kLeadership};

/// \brief The number of attribute kinds (\c kCount as \c std::size_t) —
/// the bound of \c AttributeSet's storage and of the generative checks.
inline constexpr std::size_t kAttributeCount =
    static_cast<std::size_t>(AttributeKind::kCount);

static_assert(std::size(kAllAttributes) == kAttributeCount,
              "every AttributeKind must appear in kAllAttributes, in enum "
              "declaration order");

// ---------------------------------------------------------------------------
// The scale
// ---------------------------------------------------------------------------

/// \brief One attribute's value.
///
/// An integer ordinal on the specification's 0--100 scale: exact
/// validation (no NaN/epsilon cases), trivial determinism, constexpr
/// factories. The codebase's floats are continuous quantities (\c Vec2
/// metres, speeds, utility scores); attributes are the coarser authored
/// layer, and continuous math happens at the consumer seam — via \c
/// attributeFraction or the scoring terms (SIM-036) — not here.
using AttributeValue = std::int32_t;

/// \brief The scale's lower bound (inclusive).
inline constexpr AttributeValue kMinAttributeValue = 0;

/// \brief The scale's upper bound (inclusive) — the specification's range.
inline constexpr AttributeValue kMaxAttributeValue = 100;

/// \brief The neutral value: the midpoint of the authored range.
///
/// "An average character". The default for unauthored definitions —
/// unauthored means average, not degenerate — and never a hidden input to
/// any calculation.
inline constexpr AttributeValue kNeutralAttributeValue = 50;

// ---------------------------------------------------------------------------
// AttributeSet
// ---------------------------------------------------------------------------

/// \brief The seven attribute values of one agent definition.
///
/// Validate-once immutable value (the \c RoomDefinition posture): the
/// only construction paths are \c tryCreate and \c neutral(), so every
/// instance in existence holds seven values in
/// [\c kMinAttributeValue, \c kMaxAttributeValue] — consumers may trust
/// the invariant without re-validating. A plain value: trivially
/// copyable, no identity, no behaviour; authored once, shared by every
/// instance spawned from the definition.
///
/// Storage is the enum-keyed array, not seven named fields: the
/// validation loop, \c neutral() and the test battery iterate \c
/// kAllAttributes, and an added kind is a one-line enum change with
/// automatic coverage (the \c static_assert catches omissions). The enum
/// carries the names.
class AttributeSet {
public:
  /// \brief Validate and construct from values in \c kAllAttributes order.
  ///
  /// All-or-nothing: one value outside the range rejects the whole set.
  /// There is no failure state in between — either every value is valid
  /// and the set exists, or it does not (\c RoomDefinition::tryCreate's
  /// posture). Out-of-range input is rejected, never repaired: clamping
  /// would hide authoring bugs and invent a second scale rule.
  ///
  /// \param values one value per kind, in \c kAllAttributes declaration
  ///   order.
  /// \return the validated set, or \c std::nullopt when any value is
  ///   outside [\c kMinAttributeValue, \c kMaxAttributeValue].
  static constexpr std::optional<AttributeSet> tryCreate(
      std::array<AttributeValue, kAttributeCount> values) noexcept {
    for (const AttributeValue value : values) {
      if (value < kMinAttributeValue || value > kMaxAttributeValue) {
        return std::nullopt;
      }
    }
    AttributeSet set;
    set.values_ = values;
    return set;
  }

  /// \brief The all-neutral set (\c kNeutralAttributeValue everywhere).
  ///
  /// Valid by construction; the default for unauthored definitions
  /// (\c CharacterProperties uses it as the member default). The midpoint
  /// of the authored range — "an average character" — and never a hidden
  /// calculation input.
  static constexpr AttributeSet neutral() noexcept {
    AttributeSet set;
    set.values_.fill(kNeutralAttributeValue);
    return set;
  }

  /// \brief One attribute's value.
  ///
  /// Invariant: always within [\c kMinAttributeValue, \c kMaxAttributeValue]
  /// — no bounds check, because every instance satisfies it by
  /// construction and every kind below \c kCount indexes the array
  /// (completeness-asserted). \c kCount is a sentinel, never a real
  /// attribute; passing it is a programming error (the same posture as
  /// \c ObjectiveType's sentinel).
  constexpr AttributeValue get(AttributeKind kind) const noexcept {
    return values_[static_cast<std::size_t>(kind)];
  }

  /// \brief Value comparison (tests, determinism pins).
  friend constexpr bool operator==(AttributeSet, AttributeSet) = default;

private:
  /// The seven values, indexed by \c AttributeKind.
  std::array<AttributeValue, kAttributeCount> values_{};

  /// Private: only \c tryCreate and \c neutral() construct sets, so every
  /// instance satisfies the range invariant. Explicitly \c constexpr so
  /// the class stays a literal type (the defaulted \c operator== below
  /// requires it).
  constexpr AttributeSet() = default;
};

// ---------------------------------------------------------------------------
// The evaluation helper
// ---------------------------------------------------------------------------

/// \brief The scale's single conversion rule: 0--100 → [0, 1].
///
/// 0→0.0, 50→0.5, 100→1.0, linear and total over the valid domain. This
/// is **unit conversion, not a probability and not a bonus**: nothing
/// reads a fraction as a likelihood (SIM-022 §3.9's attribute posture),
/// and the domain mappings (which attribute influences which system's
/// calculations) are SIM-036's.
///
/// Precondition: a valid value — any \c AttributeSet::get result, or any
/// value \c tryCreate accepted. Out-of-range inputs cannot come from a
/// set; passing one is a programming error, and this helper neither
/// clamps nor rejects (a silent repair would be a second scale rule).
constexpr float attributeFraction(AttributeValue value) noexcept {
  return static_cast<float>(value) / static_cast<float>(kMaxAttributeValue);
}

/// \brief The consumer-side normaliser: sanitise a hand-supplied fraction
/// before a centred consumer formula reads it (SIM-036).
///
/// The public attribute-modifier functions (\c effectivePerceptionRange,
/// \c effectiveRangeFrom, \c movementSpeed, \c planningBoundsFor,
/// \c exertionScale) take fractions
/// as values — the same purity discipline as \c attributeFraction — so a
/// caller can hand them anything. This is the one rule keeping that open
/// door fail-closed:
///
/// - a value within [0, 1] passes through bit-exactly (every
///   \c attributeFraction result and every \c attributeFractionsOf entry);
/// - a finite value outside [0, 1] clamps to the bound ("maximally aware"
///   survives — the \c kUnitClamp philosophy: the exact magnitude was
///   out-of-scale anyway);
/// - a **non-finite** value (NaN, ±inf) becomes the neutral 0.5f: the
///   no-modulation input of every centred consumer formula
///   (\c 1 + (f − 0.5) × 2 × w), so a broken input cannot fail a domain
///   open — e.g. a NaN perception range would make \c separation > range
///   false for every target, silently detecting everyone.
///
/// The neutral fallback matches \c attributeFractionsOf's fail-closed
/// doctrine (an unresolvable agent is average, never extreme) and
/// \c AttributeSet::neutral()'s billing ("unauthored means average, not
/// degenerate"). Valid inputs — every value a resolver or a validated set
/// can produce — never reach the branches, so the normaliser is free for
/// hot consumer sites.
constexpr float attributeFractionNormalised(float fraction) noexcept {
  if (std::isfinite(fraction)) {
    // Finite out-of-range clamps to the bound (the kUnitClamp philosophy:
    // "maximally aware" survives — the exact magnitude was out of scale
    // anyway).
    if (fraction < 0.0f) {
      return 0.0f;
    }
    if (fraction > 1.0f) {
      return 1.0f;
    }
    return fraction;
  }
  // NaN fails both bounds; ±inf fails one. Neutral is the no-effect
  // input of every centred formula.
  return 0.5f;
}

} // namespace barricade