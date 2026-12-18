#pragma once

/// \file
/// \brief Character personality: the four core behavioural tendencies
/// (SIM-031).
///
/// \par What this is
/// The tendency layer of an agent: \c PersonalityTraitKind names the four
/// core traits (risk preference, sociability, caution, emotional
/// stability), \c PersonalityDefinition holds one validated tendency per
/// trait on the signed −100…+100 scale, and \c tendencyFraction is the
/// single rule converting the scale to a [−1, 1] weight. The module is
/// pure data — no \c WorldState, no entt, no behaviour — so it is reusable
/// by future agent kinds and by tooling. See docs/systems/personality.md
/// for the full discussion.
///
/// \par Tendencies, not capabilities
/// Personality says how an agent **tends to behave** — not what it *can*
/// do (that is the attribute layer, SIM-030) and not how it currently
/// *feels* (that is psychology, SIM-033's runtime state). It is authored
/// content: it fills \c CharacterProperties::personality (the SIM-010
/// placeholder's named sibling slot). Runtime state references the
/// definition by id and never copies tendency data — the SIM-010
/// definition/runtime split is inherited structurally, and there is
/// nothing to drift. Whether personality ever changes during a scenario
/// (the plan's open question on character progression) stays open; the
/// authored set is the baseline and a progression ticket would add a
/// runtime overlay.
///
/// \par The bipolar scale
/// Tendencies are **axes, not quality scales**: risk-seeking vs
/// risk-averse, sociable vs reserved, cautious vs reckless, steady vs
/// reactive — neither pole of any trait is "better", and the signed scale
/// says so structurally (an unsigned scale would encode direction as
/// quality). Neutral (0, "no leaning") is the default for unauthored
/// definitions — unauthored means balanced, not degenerate — and never a
/// hidden input to any calculation.
///
/// \par The validate-once invariant
/// The only ways to obtain a \c PersonalityDefinition are \c tryCreate
/// (which rejects any value outside [−100, +100], all-or-nothing) and
/// \c neutral() (all-0, valid by construction); the default constructor is
/// private. Every instance in existence therefore holds four in-range
/// tendencies, and downstream consumers (SIM-033/035/037) may trust the
/// invariant without re-validating — the \c AttributeSet /
/// \c RoomDefinition posture: invalid data is unconstructable, not merely
/// discouraged.
///
/// \par Non-conflation with attributes
/// Traits and attributes are **independent axes**: no code path derives,
/// correlates or cross-validates one from the other. Bravery (attribute)
/// is the capacity to endure threat; caution (trait) is the disposition
/// to harm-averse conduct — a brave-but-reckless character is expressible
/// only because the axes are independent (the SIM-031 ticket's directive;
/// SIM-031 proposal §3.5).
///
/// \par Closed vocabulary
/// \c PersonalityTraitKind is closed and append-only, with the
/// \c ObjectiveType/\c ActionKind/\c AttributeKind completeness
/// discipline: a \c kCount sentinel, \c kAllPersonalityTraits in
/// declaration order, and a \c static_assert catching any omission at
/// compile time. Adding a fifth trait later is a one-line enum change;
/// the validation loop and the test battery iterate the array sized by
/// \c kPersonalityTraitCount (values in \c kAllPersonalityTraits order),
/// so coverage follows automatically.

#include <array>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <optional>

namespace barricade {

// ---------------------------------------------------------------------------
// The personality traits
// ---------------------------------------------------------------------------

/// \brief The four core behavioural tendencies, in authored order.
///
/// Each trait is a behavioural tendency on the signed −100…+100 bipolar
/// scale. The per-trait comments record which milestone reads which
/// trait — documentation of intent, not wiring: SIM-033/035/036/037 own
/// the mappings. Closed and append-only: \c kCount is a sentinel,
/// \c kAllPersonalityTraits lists every trait in declaration order, and
/// the \c static_assert below catches any omission at compile time.
enum class PersonalityTraitKind : std::uint8_t {
  kRiskPreference,     ///< Pull toward uncertain outcomes — a choice
                       ///<   tendency (SIM-036/037 risk evaluation).
  kSociability,        ///< Pull toward company and cooperation (SIM-035's
                       ///<   relationships read this tendency).
  kCaution,            ///< Harm-averse conduct — an execution tendency,
                       ///<   not a capacity (SIM-036/037 risk evaluation;
                       ///<   the "without becoming reckless" counterweight
                       ///<   SIM-037/038 require).
  kEmotionalStability, ///< Composure and recovery under emotional load
                       ///<   (the ticket's "emotional tendencies"; SIM-033's
                       ///<   fear accumulation/recovery reads this).
  kCount,              ///< Sentinel: never a real trait; keeps the
                       ///< completeness static_assert compile-checked.
};

/// \brief Every personality trait, in enum declaration order.
inline constexpr PersonalityTraitKind kAllPersonalityTraits[] = {
    PersonalityTraitKind::kRiskPreference, PersonalityTraitKind::kSociability,
    PersonalityTraitKind::kCaution, PersonalityTraitKind::kEmotionalStability};

/// \brief The number of personality traits (\c kCount as \c std::size_t) —
/// the bound of \c PersonalityDefinition's storage and of the test
/// battery.
inline constexpr std::size_t kPersonalityTraitCount =
    static_cast<std::size_t>(PersonalityTraitKind::kCount);

static_assert(std::size(kAllPersonalityTraits) == kPersonalityTraitCount,
              "every PersonalityTraitKind must appear in "
              "kAllPersonalityTraits, in enum declaration order");

// ---------------------------------------------------------------------------
// The scale
// ---------------------------------------------------------------------------

/// \brief One trait's tendency value.
///
/// A signed integer on the −100…+100 bipolar scale: exact validation (no
/// NaN/epsilon cases), trivial determinism, constexpr factories — SIM-030's
/// authoring discipline for \c AttributeValue. The sign carries direction
/// (which pole the character leans to), the magnitude carries strength.
/// The codebase's floats are continuous quantities (utility scores, term
/// weights); tendencies are the coarser authored layer, and continuous
/// math happens at the consumer seam — via \c tendencyFraction or the
/// terms seam (SIM-036/037) — not here.
using PersonalityTendency = std::int32_t;

/// \brief The scale's lower bound (inclusive) — the negative pole of
///   every trait's axis.
inline constexpr PersonalityTendency kMinPersonalityTendency = -100;

/// \brief The scale's upper bound (inclusive) — the positive pole of
///   every trait's axis.
inline constexpr PersonalityTendency kMaxPersonalityTendency = 100;

/// \brief The neutral value: the midpoint of the authored range.
///
/// "No leaning" on every axis. The default for unauthored definitions —
/// unauthored means balanced, not degenerate — and never a hidden input
/// to any calculation.
inline constexpr PersonalityTendency kNeutralPersonalityTendency = 0;

// ---------------------------------------------------------------------------
// PersonalityDefinition
// ---------------------------------------------------------------------------

/// \brief The four behavioural tendencies of one agent definition.
///
/// Validate-once immutable value (the \c RoomDefinition / \c AttributeSet
/// posture): the only construction paths are \c tryCreate and \c neutral(),
/// so every instance in existence holds four values in
/// [\c kMinPersonalityTendency, \c kMaxPersonalityTendency] — consumers
/// may trust the invariant without re-validating. A plain value:
/// trivially copyable, no identity, no behaviour; authored once, shared
/// by every instance spawned from the definition.
///
/// Storage is the enum-keyed array, not four named fields: the
/// validation loop, \c neutral() and the test battery iterate the array
/// sized by \c kPersonalityTraitCount (values in \c kAllPersonalityTraits
/// order), and an added trait is a one-line enum change with automatic
/// coverage (the \c static_assert catches omissions). The enum carries
/// the names.
class PersonalityDefinition {
public:
  /// \brief Validate and construct from tendencies in
  ///   \c kAllPersonalityTraits order.
  ///
  /// All-or-nothing: one value outside the range rejects the whole set.
  /// There is no failure state in between — either every value is valid
  /// and the definition exists, or it does not (\c AttributeSet::tryCreate's
  /// posture). Out-of-range input is rejected, never repaired: clamping
  /// would hide authoring bugs and invent a second scale rule.
  ///
  /// \param tendencies one tendency per trait, in \c kAllPersonalityTraits
  ///   declaration order.
  /// \return the validated definition, or \c std::nullopt when any value
  ///   is outside [\c kMinPersonalityTendency, \c kMaxPersonalityTendency].
  static constexpr std::optional<PersonalityDefinition> tryCreate(
      std::array<PersonalityTendency, kPersonalityTraitCount>
          tendencies) noexcept {
    for (const PersonalityTendency tendency : tendencies) {
      if (tendency < kMinPersonalityTendency ||
          tendency > kMaxPersonalityTendency) {
        return std::nullopt;
      }
    }
    PersonalityDefinition definition;
    definition.tendencies_ = tendencies;
    return definition;
  }

  /// \brief The all-neutral definition (\c kNeutralPersonalityTendency
  ///   everywhere).
  ///
  /// Valid by construction; the default for unauthored definitions
  /// (\c CharacterProperties uses it as the member default). The midpoint
  /// of the authored range — "no leaning" — and never a hidden calculation
  /// input.
  static constexpr PersonalityDefinition neutral() noexcept {
    PersonalityDefinition definition;
    definition.tendencies_.fill(kNeutralPersonalityTendency);
    return definition;
  }

  /// \brief One trait's tendency value.
  ///
  /// Invariant: always within
  /// [\c kMinPersonalityTendency, \c kMaxPersonalityTendency] — no bounds
  /// check, because every instance satisfies it by construction and every
  /// trait below \c kCount indexes the array (completeness-asserted).
  /// \c kCount is a sentinel, never a real trait; passing it is a
  /// programming error (the same posture as \c AttributeKind's sentinel).
  constexpr PersonalityTendency
  get(PersonalityTraitKind trait) const noexcept {
    return tendencies_[static_cast<std::size_t>(trait)];
  }

  /// \brief Value comparison (tests, determinism pins).
  friend constexpr bool
  operator==(PersonalityDefinition, PersonalityDefinition) = default;

private:
  /// The four tendencies, indexed by \c PersonalityTraitKind.
  std::array<PersonalityTendency, kPersonalityTraitCount> tendencies_{};

  /// Private: only \c tryCreate and \c neutral() construct definitions, so
  /// every instance satisfies the range invariant. Explicitly \c constexpr
  /// so the class stays a literal type (the defaulted \c operator== above
  /// requires it — SIM-030's build error is the lesson).
  constexpr PersonalityDefinition() = default;
};

// ---------------------------------------------------------------------------
// The evaluation helper
// ---------------------------------------------------------------------------

/// \brief The scale's single conversion rule: −100…+100 → [−1, 1].
///
/// −100→−1.0, 0→0.0, +100→+1.0, linear, sign-preserving and total over
/// the valid domain. This is **unit conversion, not a probability, not a
/// bonus and not an interpretation**: the sign carries direction (which
/// pole the character leans to) and the magnitude carries strength, but
/// nothing reads a fraction as a likelihood (SIM-022 §3.9's posture), and
/// what a leaning *means* for a given domain is the consumer's mapping
/// (SIM-036/037) — this helper stays mute about it.
///
/// Precondition: a valid value — any \c PersonalityDefinition::get
/// result, or any value \c tryCreate accepted. Out-of-range inputs cannot
/// come from a definition; passing one is a programming error, and this
/// helper neither clamps nor rejects (a silent repair would be a second
/// scale rule).
constexpr float tendencyFraction(PersonalityTendency tendency) noexcept {
  return static_cast<float>(tendency) /
         static_cast<float>(kMaxPersonalityTendency);
}

} // namespace barricade