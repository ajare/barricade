#pragma once

/// \file
/// \brief Entity registry: stable identity for runtime entities (SIM-002).
///
/// \par What this is
/// \c EntityRegistry is the single authority for entity identity in the
/// simulation: creation, destruction, lookup and lifecycle observation. It
/// wraps an \c entt::registry (vendored entt v4.0.0) and exposes it through
/// the strongly typed identifiers defined in \c ids.hpp.
///
/// \par Scope rule (review decision)
/// entt entities are used **only for characters, threats and world
/// objects**. Rooms, doors, the navigation graph and environment definitions
/// are *not* entities; they are explicit data structures owned by
/// \c WorldState (SIM-003) and later tickets.
///
/// \par ID scheme (the ticket's "decide and document" requirement)
/// entt's packed generational handles: \c entt::entity is a 32-bit value
/// (20-bit index + 12-bit version). Version checking is built into
/// \c entt::registry::valid, so a handle to a destroyed entity never
/// resolves again, and slot reuse can never make an old handle refer to the
/// new occupant — identity safety is structural, not conventional.
///
/// \par The id bridge
/// SIM-001's \c EntityId remains an opaque \c uint64 token. The registry
/// stores entt's packed 32-bit handle inside that token (low 32 bits; the
/// upper bits are always zero for issued tokens). SIM-001's invalid sentinel
/// (\c uint64 max) therefore never collides with a real handle. Tokens are
/// forgeable by construction (\c EntityId(5) compiles); every registry
/// operation rejects unissued, foreign or garbage tokens safely.
///
/// \par Validity semantics — two distinct notions
/// - \c EntityId::valid() (SIM-001): "this token is not the invalid
///   sentinel". Says nothing about liveness.
/// - \c EntityRegistry::valid(): "this token resolves to a live entity".
///   Returns \c false for *every* non-live token — default/invalid, stale
///   (destroyed, version mismatched), never-issued, foreign or garbage —
///   with no undefined behaviour. A "was allocated once" (\c stale())
///   distinction is deliberately not provided: entt does not expose
///   ever-existed information, and safe detection is what the ticket
///   requires.
///
/// \par Determinism and limits
/// entt is single-threaded and uses no internal randomness, so the same
/// operation sequence always yields the same state. Iteration order is
/// deterministic but depends on create/destroy history: code that needs an
/// order must sort explicitly (e.g. by token); never assume creation order.
/// Accepted capacity limits: ~1M live entities (20-bit index) and slot
/// version wrap after 4096 reuses of one slot (12-bit version).
///
/// \par Identity vs state
/// The registry holds identity only — no components, payloads or type tags.
/// State-owning systems attach entt components through the documented seam
/// \c enttRegistry(); identity operations must never route through it.

#include "barricade/core/ids.hpp"
#include "barricade/core/status.hpp"

#include <entt/entity/registry.hpp>

#include <cstddef>
#include <cstdint>
#include <limits>
#include <vector>

namespace barricade {

/// \brief Lifecycle observer for entity creation and destruction.
///
/// Callbacks are synchronous and fire inside \c EntityRegistry::create /
/// \c destroy, after the underlying state change. The registry does not
/// queue; SIM-005 realises the enqueuing option: \c WorldState registers
/// an internal bridge observer that turns creations and destructions into
/// \c EntityCreated/\c EntityDestroyed events on the world's event bus.
/// Observers must not destroy entities from within their callbacks (the
/// notification list is snapshotted, but re-entrant identity mutation is
/// undefined behaviour territory).
class EntityLifecycleObserver {
public:
  virtual ~EntityLifecycleObserver() = default;

  /// \brief Called after an entity has been created.
  virtual void onEntityCreated(EntityId id) = 0;

  /// \brief Called after an entity has been destroyed.
  virtual void onEntityDestroyed(EntityId id) = 0;
};

/// \brief Authority for entity identity: create, destroy, lookup, observe.
///
/// Owns an \c entt::registry. Non-copyable (it owns registry state).
class EntityRegistry {
public:
  EntityRegistry() = default;

  EntityRegistry(const EntityRegistry &) = delete;
  EntityRegistry &operator=(const EntityRegistry &) = delete;

  /// \brief Create an entity and return its live identifier token.
  ///
  /// Never returns an invalid token. Fires \c onEntityCreated to all
  /// observers.
  EntityId create();

  /// \brief Destroy the entity behind a live token.
  /// \return \c Status::kOk on success; \c Status::kFailure if the token is
  /// not live (invalid, stale, foreign or garbage), in which case nothing
  /// changes and no callbacks fire.
  Status destroy(EntityId id);

  /// \brief True iff the token resolves to a live entity.
  ///
  /// Safe for every possible input; see the file-level validity notes.
  bool valid(EntityId id) const;

  /// \brief Number of currently alive entities.
  std::size_t aliveCount() const noexcept;

  /// \brief Register a lifecycle observer.
  ///
  /// Observers are notified in registration order. Adding the same observer
  /// twice results in double notification (no deduplication).
  void addObserver(EntityLifecycleObserver &observer);

  /// \brief Unregister a previously added observer.
  ///
  /// No-op if the observer was not added.
  void removeObserver(EntityLifecycleObserver &observer);

  /// \brief Controlled seam to the underlying entt registry.
  ///
  /// For state-owning systems (SIM-003+) to emplace/view components on
  /// entities. Guardrails: identity operations never route through this
  /// accessor; systems receive the registry via \c WorldState, not through
  /// globals.
  entt::registry &enttRegistry() noexcept;

  /// \brief Read-only controlled seam (SIM-010).
  ///
  /// Same guardrails as the mutable accessor; for read-only phases that
  /// hold \c const WorldState& (SIM-003 access contract). entt's const
  /// \c try_get is available on this overload.
  const entt::registry &enttRegistry() const noexcept;

  /// \brief Opaque token -> entt handle (SIM-010: made public so component
  /// attachments and lookups share one conversion, instead of duplicating
  /// the range guard).
  ///
  /// Returns false for tokens that cannot encode an entt handle (e.g. the
  /// SIM-001 sentinel or values above the 32-bit range). Pure function;
  /// tokens issued by \c create() always convert.
  static bool tokenToEntt(EntityId id, entt::entity &out) noexcept;

  /// \brief entt handle -> opaque token (SIM-012: made public, symmetric
  /// with \c tokenToEntt, same guardrail posture).
  ///
  /// The inverse direction for systems that iterate the entt registry
  /// directly (e.g. a component view) and must turn handles back into
  /// tokens to publish events or call token-addressed operations. Pure
  /// function; the low 32 bits carry the handle, the upper bits are zero.
  static EntityId tokenFromEntt(entt::entity entity) noexcept;

private:
  void notifyCreated(EntityId id);
  void notifyDestroyed(EntityId id);

  entt::registry registry_;
  std::vector<EntityLifecycleObserver *> observers_;
};

} // namespace barricade