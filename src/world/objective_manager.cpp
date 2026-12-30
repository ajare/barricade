// SIM-019: ObjectiveManager implementation. See objective_manager.hpp
// for the ownership model, the rule families and the invariants.
//
// This TU takes WorldState& parameters and calls the instance layer —
// the manager holds no world reference (D1). Delegated free calls are
// qualified (barricade::…): inside a member of ObjectiveManager, the
// class scope hides the namespace-scope functions of the same name, so
// an unqualified delegated call would resolve to the manager's own
// overload set (a compile error by signature — safe failure — but the
// qualification is the documented rule, §3.2).

#include "barricade/world/objective_manager.hpp"

#include "barricade/world/character.hpp"
#include "barricade/world/world_state.hpp"

#include <cmath> // std::isfinite — D3's finiteness guard

namespace barricade {

// ---------------------------------------------------------------------------
// Internal helpers
// ---------------------------------------------------------------------------

ObjectiveManager::HoldingRef ObjectiveManager::locateHolding(
    const WorldState &world, ObjectiveId id) noexcept {
  for (auto &[owner, set] : sets_) {
    // D12: dead-owner holdings are invisible — the owner-liveness
    // filter is the boundary check every id-addressed operation
    // inherits (there is no separate dead-owner rejection). A generational
    // token makes a destroyed agent's id unresolvable, so a stale
    // entry can never name a live agent. SIM-042: the filter is
    // findAgent — the kind-agnostic check covering characters and
    // threats alike.
    if (findAgent(world, owner) == nullptr) {
      continue;
    }
    if (set.primary.has_value() && set.primary->instance.id == id) {
      return HoldingRef{&set, &set.primary, owner};
    }
    for (auto &secondary : set.secondaries) {
      if (secondary.has_value() && secondary->instance.id == id) {
        return HoldingRef{&set, &secondary, owner};
      }
    }
  }
  return HoldingRef{}; // not found (or invisible)
}

void ObjectiveManager::runCascade(ObjectiveSet &set) noexcept {
  // §3.9b: if the primary slot is empty and an eligible holding exists,
  // promote the best eligible secondary. The primary occupied → nothing
  // to do (the invariant holds).
  if (set.primary.has_value()) {
    return;
  }
  std::optional<ObjectiveEntry> *best = nullptr;
  for (auto &secondary : set.secondaries) {
    if (!secondary.has_value()) {
      continue;
    }
    // Suspended secondaries never promote (D8b): eligibility is status
    // == kActive, the same rule as eligibleCount.
    if (secondary->instance.status != ObjectiveStatus::kActive) {
      continue;
    }
    // Total order: highest priority wins; ties (IEEE equality — the
    // -0.0/0.0 sign pair included) break to the lowest id (issuance
    // order). Priorities are finite (D3's boundary guard), so the first
    // key is total too. (*best)->… — best is a pointer to the optional
    // slot; secondary is the optional itself (operator-> applies).
    if (best == nullptr || secondary->priority > (*best)->priority ||
        (secondary->priority == (*best)->priority &&
         secondary->instance.id < (*best)->instance.id)) {
      best = &secondary;
    }
  }
  if (best == nullptr) {
    // No eligible secondary: an all-suspended set legitimately leaves
    // the primary empty — the invariant ("if any eligible holding
    // exists, the primary slot is occupied") is untouched.
    return;
  }
  // The winner moves to the primary slot; every field (priority
  // included) is untouched; its vacated secondary slot stays empty —
  // no index shuffling (positions are stable facts, §3.12). No event
  // (D11): slot standing is queryable state.
  ObjectiveEntry promoted = best->value();
  promoted.slot = ObjectiveSlot::kPrimary;
  set.primary = promoted;
  *best = std::nullopt;
}

void ObjectiveManager::eraseHolding(HoldingRef ref) noexcept {
  // The instance was already terminated and published by the delegate
  // (the terminal event is the record; the holding is erased — terminal
  // instances are ended events, not state, §3.4).
  *ref.slot = std::nullopt;
  if (ref.set->heldCount() == 0) {
    // Erase-on-empty (§3.4): a set exists in storage only while it
    // holds something — "holds nothing" and "no entry" are one fact.
    sets_.erase(ref.owner);
  } else {
    // The cascade postcondition (§3.9b): the removal may have emptied
    // the primary slot with eligible secondaries in hand.
    runCascade(*ref.set);
  }
}

// ---------------------------------------------------------------------------
// Insertion (D5)
// ---------------------------------------------------------------------------

ObjectiveInsertResult ObjectiveManager::insertObjective(
    WorldState &world, AgentId owner, const ObjectiveDefinition &definition,
    const ObjectiveTarget &target, ObjectiveSource source, float priority,
    ObjectiveId &out) {
  // 1. Owner — a live **agent** (SIM-042: the check widened from
  // characters to agents; findAgent is the kind-agnostic liveness
  // resolver). Checked first so a doomed insert consumes no id and
  // touches no state.
  if (findAgent(world, owner) == nullptr) {
    return ObjectiveInsertResult::kInvalidOwner;
  }
  // 2. Capacity — looked up, not created (§3.4: the entry exists only
  // when a placement succeeds). Checked before issuance: a full-set
  // rejection consumes no id.
  auto existing = sets_.find(owner);
  if (existing != sets_.end()) {
    const ObjectiveSet &set = existing->second;
    if (set.primary.has_value() && set.secondaries[0].has_value() &&
        set.secondaries[1].has_value()) {
      return ObjectiveInsertResult::kSlotsFull;
    }
  }
  // 3. Priority — finite only (D3): the cascade's total order needs it;
  // NaN silently breaks "highest priority" into an arbitrary result.
  if (!std::isfinite(priority)) {
    return ObjectiveInsertResult::kInvalidPriority;
  }
  // 4. Issuance (D4): the AgentCatalog shape — starts at 1, never
  // issues the invalid sentinel, exhaustion is a checked result.
  if (nextId_ >= ObjectiveId::kInvalidRaw) {
    return ObjectiveInsertResult::kIdExhausted;
  }
  const ObjectiveId id(nextId_++);
  // 5. Creation — startObjective is the only creation path (SIM-018's
  // contract, inherited whole). On failure: out untouched, nothing
  // published, the issued id consumed (a documented gap, D4).
  ObjectiveInstance instance;
  const ObjectiveStartResult started =
      barricade::startObjective(world, instance, owner, id, definition,
                                target, source);
  switch (started) {
    case ObjectiveStartResult::kStarted:
      break;
    case ObjectiveStartResult::kInvalidOwner:
      // Unreachable: step 1 validated the owner. Kept so the mapping is
      // total for every ObjectiveStartResult value.
      return ObjectiveInsertResult::kInvalidOwner;
    case ObjectiveStartResult::kInvalidId:
      // Unreachable: step 4 issued a valid id (the guard excludes the
      // sentinel). Kept for totality; kIdExhausted is the id-space
      // rejection this result enum carries.
      return ObjectiveInsertResult::kIdExhausted;
    case ObjectiveStartResult::kTargetKindMismatch:
      return ObjectiveInsertResult::kTargetKindMismatch;
    case ObjectiveStartResult::kTargetInvalid:
      return ObjectiveInsertResult::kTargetInvalid;
  }
  // 6. Placement — primary if empty, else the first empty secondary
  // (step 2 guarantees one exists). No eviction, no promotion cascade
  // trigger (a new secondary never displaces a held primary — that is
  // replacement's job, D6); the cascade postcondition still runs
  // uniformly below so invariant 3 is a property of the whole API.
  ObjectiveSet &set = sets_[owner];
  ObjectiveEntry entry;
  entry.instance = instance;
  entry.priority = priority;
  if (!set.primary.has_value()) {
    entry.slot = ObjectiveSlot::kPrimary;
    set.primary = entry;
  } else if (!set.secondaries[0].has_value()) {
    entry.slot = ObjectiveSlot::kSecondary;
    set.secondaries[0] = entry;
  } else {
    entry.slot = ObjectiveSlot::kSecondary;
    set.secondaries[1] = entry;
  }
  out = id;
  runCascade(set); // provably a no-op here (an empty primary took the
                    // new entry; an occupied primary is untouched) —
                    // run uniformly, §3.9b.
  return ObjectiveInsertResult::kInserted;
}

// ---------------------------------------------------------------------------
// Replacement (D6)
// ---------------------------------------------------------------------------

ObjectiveReplaceResult ObjectiveManager::replaceObjective(
    WorldState &world, ObjectiveId displaced,
    const ObjectiveDefinition &definition, const ObjectiveTarget &target,
    ObjectiveSource source, float priority, ObjectiveId &out) {
  // 1. Displaced — located through the dead-owner-filtered scan: a dead
  // owner's holding is invisible → kUnknownObjective, and there is no
  // separate dead-owner rejection (D12; ObjectiveReplaceResult carries
  // no kInvalidOwner). Nothing changed.
  const HoldingRef ref = locateHolding(world, displaced);
  if (ref.slot == nullptr) {
    return ObjectiveReplaceResult::kUnknownObjective;
  }
  // 2. Owner — a scope rule, not a check: the new objective belongs to
  // the displaced entry's owner (ref.owner — replacement is one agent
  // changing its mind, not a transfer). No liveness check needed: under
  // the filtering a displaced that reaches here always has a live owner.
  // 3. Priority — finite only (D3). No slots check: the displaced slot
  // is about to be vacated.
  if (!std::isfinite(priority)) {
    return ObjectiveReplaceResult::kInvalidPriority;
  }
  // 4. Issuance (D4).
  if (nextId_ >= ObjectiveId::kInvalidRaw) {
    return ObjectiveReplaceResult::kIdExhausted;
  }
  const ObjectiveId id(nextId_++);
  // 5. Creation — make-before-break: the new instance is fully created,
  // validated and published (ObjectiveStarted) BEFORE the displaced is
  // ended. Every failure mode occurs while the displaced and every
  // other holding are still exactly as they were — AC3 is unreachable
  // by construction (§3.7). On failure: out untouched, the displaced
  // survives, the issued id is consumed (a documented gap, D4).
  ObjectiveInstance instance;
  const ObjectiveStartResult started =
      barricade::startObjective(world, instance, ref.owner, id, definition,
                                target, source);
  switch (started) {
    case ObjectiveStartResult::kStarted:
      break;
    case ObjectiveStartResult::kInvalidOwner:
      // Unreachable: the displaced's owner is live (step 1's filtering
      // + D12). Kept for totality.
      return ObjectiveReplaceResult::kUnknownObjective;
    case ObjectiveStartResult::kInvalidId:
      // Unreachable: step 4 issued a valid id. Kept for totality.
      return ObjectiveReplaceResult::kIdExhausted;
    case ObjectiveStartResult::kTargetKindMismatch:
      return ObjectiveReplaceResult::kTargetKindMismatch;
    case ObjectiveStartResult::kTargetInvalid:
      return ObjectiveReplaceResult::kTargetInvalid;
  }
  // 6. Swap — abandon the displaced with kSuperseded (D10). Total: the
  // holding invariant guarantees a non-terminal status (entries enter
  // only via a successful startObjective and are erased on kApplied),
  // and abandon is defined from both non-terminals — no failure path
  // exists after step 5; this is an invariant comment, not a rollback
  // branch (§3.7). Then place the new entry in the displaced's slot —
  // the assignment erases the (now terminal) displaced entry and places
  // the new one in one step.
  ObjectiveInstance &displacedInstance = (*ref.slot)->instance;
  const ObjectiveTransitionResult abandoned =
      barricade::abandonObjective(world, displacedInstance,
                                  ObjectiveAbandonReason::kSuperseded);
  (void)abandoned; // kApplied by the invariant above (§3.7 step 6).
  const ObjectiveSlot displacedSlot =
      (ref.slot == &ref.set->primary) ? ObjectiveSlot::kPrimary
                                      : ObjectiveSlot::kSecondary;
  ObjectiveEntry entry;
  entry.instance = instance;
  entry.priority = priority;
  entry.slot = displacedSlot;
  *ref.slot = entry;
  out = id;
  // The cascade postcondition (§3.9b): if the primary slot was empty
  // (the sanctioned all-suspended state), the new active entry is
  // promoted into it — the slot the entry ends in is decided by the
  // invariant, not solely by the displaced slot. Replacement itself
  // never empties the set: it loses exactly one holding and gains one.
  runCascade(*ref.set);
  return ObjectiveReplaceResult::kReplaced;
}

// ---------------------------------------------------------------------------
// Suspension (D7)
// ---------------------------------------------------------------------------

ObjectiveHoldResult ObjectiveManager::suspendObjective(WorldState &world,
                                                       ObjectiveId id) {
  // 1. Locate — a dead owner's holding is invisible (D12's filtering;
  // no separate dead-owner rejection exists). Nothing changed.
  const HoldingRef ref = locateHolding(world, id);
  if (ref.slot == nullptr) {
    return ObjectiveHoldResult::kUnknownObjective;
  }
  // 2. Delegate — the instance layer owns the transition and its event
  // (ObjectiveSuspended). Qualified: the class scope hides the free
  // function of the same name.
  ObjectiveInstance &instance = (*ref.slot)->instance;
  const ObjectiveTransitionResult result =
      barricade::suspendObjective(world, instance);
  if (result == ObjectiveTransitionResult::kApplied) {
    // Slot-retaining (D7): the slot keeps its occupant (priority and
    // position included). Suspend never cascades (§3.8): suspending
    // only deactivates — the primary slot stays occupied, an active
    // secondary waits, and the invariant of D8 is untouched.
    return ObjectiveHoldResult::kApplied;
  }
  // kWrongStatus passes through (the delegate's guard is the spec; e.g.
  // suspending an already-suspended holding). kInvalidInstance cannot
  // occur — the holding invariant guarantees a valid id (§3.8) — and is
  // mapped to kWrongStatus so the wrapper's mapping stays total without
  // a value for an unreachable case (ObjectiveHoldResult deliberately
  // carries no kInvalidInstance).
  return ObjectiveHoldResult::kWrongStatus;
}

ObjectiveHoldResult ObjectiveManager::resumeObjective(WorldState &world,
                                                      ObjectiveId id) {
  // 1. Locate (as suspend — D12's filtering).
  const HoldingRef ref = locateHolding(world, id);
  if (ref.slot == nullptr) {
    return ObjectiveHoldResult::kUnknownObjective;
  }
  // 2. Delegate (ObjectiveResumed; progress is NOT reset — the instance
  // layer's contract, inherited). Resume never re-checks target
  // validity (SIM-018 D4 — the sweep composes around it).
  ObjectiveInstance &instance = (*ref.slot)->instance;
  const ObjectiveTransitionResult result =
      barricade::resumeObjective(world, instance);
  if (result != ObjectiveTransitionResult::kApplied) {
    // kWrongStatus passes through (e.g. resuming an active holding —
    // the delegate's guard is the spec). kInvalidInstance cannot occur
    // (holding invariant); mapped to kWrongStatus for totality, as in
    // suspendObjective.
    return ObjectiveHoldResult::kWrongStatus;
  }
  // 3. Resume is NOT cascade-free (§3.8): resuming while the primary
  // slot is empty (the sanctioned all-suspended state) activates an
  // eligible holding with nothing committed, so the cascade runs as a
  // postcondition. Under the maintained invariant the resumed entry is
  // the only eligible holding when the cascade fires, so it promotes
  // itself — but the rule is stated as the same cascade so it stays
  // total. The interruption cycle (suspend-all → primary ends →
  // resume-all) lands on a consistent set.
  runCascade(*ref.set);
  return ObjectiveHoldResult::kApplied;
}

// ---------------------------------------------------------------------------
// Removal (D8) — terminal wrappers
// ---------------------------------------------------------------------------

ObjectiveHoldResult ObjectiveManager::completeObjective(WorldState &world,
                                                        ObjectiveId id) {
  // 1. Locate (D12's filtering; nothing changed on a miss).
  const HoldingRef ref = locateHolding(world, id);
  if (ref.slot == nullptr) {
    return ObjectiveHoldResult::kUnknownObjective;
  }
  // 2. Delegate — completeObjective is defined ONLY from kActive (a
  // suspended objective is not being pursued and has nothing to
  // complete; abandon it instead). kWrongStatus passes through and the
  // holding STAYS: a rejected transition ends nothing, so nothing is
  // erased. kInvalidInstance cannot occur (holding invariant); mapped
  // to kWrongStatus for totality.
  ObjectiveInstance &instance = (*ref.slot)->instance;
  const ObjectiveTransitionResult result =
      barricade::completeObjective(world, instance);
  if (result != ObjectiveTransitionResult::kApplied) {
    return ObjectiveHoldResult::kWrongStatus;
  }
  // 3. kApplied: erase the entry (and the agent's map entry if that was
  // the last holding — erase-on-empty, §3.4), then run the cascade
  // postcondition. The ending was published by the instance layer
  // (ObjectiveCompleted); the manager publishes nothing itself (D11).
  eraseHolding(ref);
  return ObjectiveHoldResult::kApplied;
}

ObjectiveHoldResult ObjectiveManager::abandonObjective(
    WorldState &world, ObjectiveId id, ObjectiveAbandonReason reason) {
  // 1. Locate (D12's filtering; nothing changed on a miss).
  const HoldingRef ref = locateHolding(world, id);
  if (ref.slot == nullptr) {
    return ObjectiveHoldResult::kUnknownObjective;
  }
  // 2. Delegate — abandonObjective is defined from BOTH non-terminals
  // (a suspended holding can be abandoned). The reason rides the
  // ObjectiveAbandoned event and is stored nowhere else. Same mapping
  // as completeObjective (kWrongStatus keeps the holding;
  // kInvalidInstance unreachable, mapped for totality).
  ObjectiveInstance &instance = (*ref.slot)->instance;
  const ObjectiveTransitionResult result =
      barricade::abandonObjective(world, instance, reason);
  if (result != ObjectiveTransitionResult::kApplied) {
    return ObjectiveHoldResult::kWrongStatus;
  }
  // 3. kApplied: erase + erase-on-empty + cascade, exactly as the
  // complete wrapper.
  eraseHolding(ref);
  return ObjectiveHoldResult::kApplied;
}

// ---------------------------------------------------------------------------
// Promotion (SIM-023) — the slot movement
// ---------------------------------------------------------------------------

ObjectiveHoldResult ObjectiveManager::promoteObjective(WorldState &world,
                                                       ObjectiveId id) {
  // 1. Locate — a dead owner's holding is invisible (D12's filtering;
  // no separate dead-owner rejection exists). Nothing changed.
  const HoldingRef ref = locateHolding(world, id);
  if (ref.slot == nullptr) {
    return ObjectiveHoldResult::kUnknownObjective;
  }
  // 2. Status — kActive only (SIM-023 D5): a suspended entry is not
  // eligible (D9), and promoting it would commit a goal the agent is
  // not pursuing. The selector never offers one (the set holds eligible
  // entries only); this is the API's fail-closed net for direct
  // callers. The holding stays on rejection, as every wrapper's.
  if ((*ref.slot)->instance.status != ObjectiveStatus::kActive) {
    return ObjectiveHoldResult::kWrongStatus;
  }
  // 3. Already primary — the transition "become primary" from primary
  // is satisfied: kApplied, nothing changed (idempotent no-op).
  if (ref.slot == &ref.set->primary) {
    return ObjectiveHoldResult::kApplied;
  }
  // 4. Fill or swap — the entry's copy becomes the winner (slot field
  // updated; every other field survives by the copy). The primary slot
  // is FILLED or EXCHANGED, never emptied, so runCascade's antecedent
  // is unreachable and the cascade does not run (§3.9b's invariant
  // preserved). No event: slot movement is queryable state (D11); the
  // decision's record is SIM-023's ObjectiveSelected, published by the
  // commit composition above the manager.
  ObjectiveEntry winner = ref.slot->value();
  winner.slot = ObjectiveSlot::kPrimary;
  if (!ref.set->primary.has_value()) {
    // Fill: the vacated secondary slot stays empty — the cascade's
    // no-shuffling rule (positions are stable facts, §3.12).
    *ref.slot = std::nullopt;
    ref.set->primary = winner;
  } else {
    // Swap: the occupant (an eligible secondary or a suspended primary
    // — the live case) exchanges positions; every field of both
    // entries survives, both slot fields update.
    ObjectiveEntry occupant = *ref.set->primary;
    occupant.slot = ObjectiveSlot::kSecondary;
    ref.set->primary = winner;
    *ref.slot = occupant;
  }
  return ObjectiveHoldResult::kApplied;
}

// ---------------------------------------------------------------------------
// Removal (D8c) — agent reclaim
// ---------------------------------------------------------------------------

void ObjectiveManager::purgeAgent(WorldState &world, AgentId owner) {
  const auto it = sets_.find(owner);
  if (it == sets_.end()) {
    return; // Unknown owner → no-op (zero events).
  }
  ObjectiveSet &set = it->second;
  // Abandon every held objective with kExplicit, in slot order
  // (primary, secondary[0], secondary[1] — deterministic, §3.9c).
  // Delegated to the instance layer DIRECTLY, not through the manager's
  // own wrappers: a wrapper-driven cascade would promote a secondary
  // into the emptying primary slot mid-purge (breaking the documented
  // slot order), and for a dead owner the wrappers could not find the
  // holdings at all (D12's filtering). No owner-liveness check —
  // reclaiming a dead agent's set is the primary job (D12, D8c);
  // findAgent on a dead owner would reject the very entries the
  // purge exists to reclaim. Each ending publishes one
  // ObjectiveAbandoned{objective, owner, kExplicit} — the record
  // channel stays total (SIM-068's "every terminal instance was
  // preceded by exactly one terminal event" holds for purged objectives
  // too). The abandons are total by the holding invariant (non-terminal
  // status → kApplied); the result needs no branch.
  if (set.primary.has_value()) {
    barricade::abandonObjective(world, set.primary->instance,
                                ObjectiveAbandonReason::kExplicit);
  }
  for (std::optional<ObjectiveEntry> &secondary : set.secondaries) {
    if (secondary.has_value()) {
      barricade::abandonObjective(world, secondary->instance,
                                  ObjectiveAbandonReason::kExplicit);
    }
  }
  // Erase the agent's entry: the set is gone (findSet/find return
  // null). The manager publishes nothing itself (D11).
  sets_.erase(it);
}

// ---------------------------------------------------------------------------
// Queries (D9)
// ---------------------------------------------------------------------------

const ObjectiveSet *ObjectiveManager::findSet(const WorldState &world,
                                              AgentId owner) const
    noexcept {
  // D12: dead = invisible. The owner-liveness filter is the one world
  // read a query makes — a boundary check (the findAgent safety
  // posture, SIM-042: any agent kind), not a validity sweep (§3.11).
  if (findAgent(world, owner) == nullptr) {
    return nullptr;
  }
  const auto it = sets_.find(owner);
  if (it == sets_.end()) {
    // Erase-on-empty (§3.4): a set exists in storage only while it
    // holds something — "holds nothing" and "no entry" are one fact.
    return nullptr;
  }
  return &it->second;
}

const ObjectiveEntry *ObjectiveManager::find(const WorldState &world,
                                             ObjectiveId id) const noexcept {
  // A scan over the sets (O(agents × 3)): no id→owner index — an index
  // would be a second source of truth to keep consistent (§3.2).
  for (const auto &[owner, set] : sets_) {
    if (findAgent(world, owner) == nullptr) {
      continue; // dead-owner holdings are invisible (D12)
    }
    if (set.primary.has_value() && set.primary->instance.id == id) {
      return &*set.primary;
    }
    for (const std::optional<ObjectiveEntry> &secondary : set.secondaries) {
      if (secondary.has_value() && secondary->instance.id == id) {
        return &*secondary;
      }
    }
  }
  return nullptr;
}

ObjectiveEntry *ObjectiveManager::find(const WorldState &world,
                                       ObjectiveId id) noexcept {
  // The mutable form: same scan, same filtering — storage handed out
  // for consumer-owned writes only (§3.11's trust boundary).
  for (auto &[owner, set] : sets_) {
    if (findAgent(world, owner) == nullptr) {
      continue; // dead-owner holdings are invisible (D12)
    }
    if (set.primary.has_value() && set.primary->instance.id == id) {
      return &*set.primary;
    }
    for (std::optional<ObjectiveEntry> &secondary : set.secondaries) {
      if (secondary.has_value() && secondary->instance.id == id) {
        return &*secondary;
      }
    }
  }
  return nullptr;
}

} // namespace barricade