#pragma once

/// \file
/// \brief The editor app shell: state shared between the imgui panels and
/// the viewport, and the GUI entry point (issue #69, proposal §4.1/§5).
///
/// The shell is a thin renderer over \c editor_lib: every piece of logic
/// it needs (rebuild, validation, shared-edge detection, projection)
/// lives in the library. If this layer ever grows real logic, that logic
/// moves down first.

#include "barricade_editor/editor_buffer.hpp"
#include "barricade_editor/path_tool.hpp"
#include "barricade_editor/rebuild.hpp"
#include "barricade_editor/sim_session.hpp"
#include "barricade/world/environment.hpp"
#include "barricade/world/orders.hpp" // kPlayerOrderPriority (the issue form's pre-fill).

#include "imgui.h"

#include <array>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace barricade {
namespace editor {

/// \brief Viewport camera: world point at the panel centre + scale.
struct ViewportCamera {
  Vec2 center{5.0f, 5.0f}; ///< World-space point shown at the panel centre.
  float zoom = 40.0f;      ///< Screen pixels per world metre.
};

/// \brief Transient viewport input state (drag / pan machine).
struct ViewportInteraction {
  enum Mode {
    kNone,         ///< Nothing held.
    kRightPending, ///< Right button held, not yet moved: a click candidate.
    kPan,          ///< Right button held and moved: panning.
    kDragVertex,   ///< Left button dragging a room vertex.
  };
  Mode mode = kNone;
  int dragRoom = -1;     ///< Room being dragged (kDragVertex).
  int dragVertex = -1;   ///< Vertex being dragged (kDragVertex).
  float pressX = 0.0f;   ///< Screen position at the current press.
  float pressY = 0.0f;
  float lastX = 0.0f;    ///< Screen position at the previous frame.
  float lastY = 0.0f;
  bool moved = false;    ///< Past the drag threshold since the press.
};

/// \brief The staged Score's context snapshot (SIM-084): the agent-state
/// inputs and per-candidate affinity pulls the Score resolved, captured at
/// Score-press time so the readout matches the factor table it explains
/// (the panel's snapshot discipline — live reads would drift from the
/// snapshot across a slider drag or a Step turn).
struct ProbeContextSnapshot {
  /// The psychology/condition readouts the scoring's context resolved
  /// (\c nullopt where a placement cannot resolve — the readout then
  /// answers "(fail-safe read)").
  std::optional<AgentPsychologyReadout> psychology;
  std::optional<AgentConditionReadout> condition;
  /// The per-candidate pulls, index-aligned with the probe set (held, then
  /// generated); \c nullopt = no relationship to consult (a non-entity
  /// target). Resolved by \c SimSession::affinityPull — the same mirror the
  /// scoring uses — never re-derived shell-side.
  std::vector<std::optional<float>> pulls;
};

/// \brief All editor state: the buffer, the simulation session (compiled
/// world + transient agents + perception), the camera, the selection, and the
/// UI's transient state.
struct AppState {
  // --- Document -----------------------------------------------------------
  EditBuffer buffer;          ///< The edit buffer: the source of truth.
  SimSession session;         ///< Runtime counterpart: the compiled world
                              ///< (environment + entities), the transient
                              ///< agent placements, canonical turns, and
                              ///< movement orders.
                              ///< Replaces the old standalone Environment.
  bool compiled = false;      ///< A compiled world exists; \c env reflects the
                              ///< last compile (staleness is \c bufferDirty's job).
  bool bufferDirty = false;   ///< Buffer changed since the last compile.
  bool fileDirty = false;     ///< Buffer changed since the last save/load.

  /// The compiled environment (the session world's). Empty when not compiled,
  /// so the many read-only call sites stay safe before the first compile.
  const Environment &env() const noexcept {
    static const Environment kEmpty;
    return session.world() != nullptr ? session.world()->environment()
                                      : kEmpty;
  }
  /// Mutable environment access (door open/close). **Precondition: compiled**
  /// — a world exists; callers gate on \c compiled (and, for edits, that the
  /// buffer is clean), matching the editor's staleness discipline.
  Environment &env() noexcept { return session.world()->environment(); }
  /// The last rebuild's report (room id mapping, skips, accepted doors).
  const RebuildReport &report() const noexcept { return session.report(); }

  // --- Viewport -----------------------------------------------------------
  ViewportCamera camera;
  ViewportInteraction interaction;
  ImVec2 viewportSize{0.0f, 0.0f}; ///< Last known viewport panel size.
  bool cameraFitPending = false; ///< Fit once the panel reports a real size
                                 ///< (a load before the first frame would
                                 ///< otherwise fit against a placeholder).
  Vec2 lastMouseWorld{0.0f, 0.0f}; ///< Cursor world position, for readouts.
  bool hasMouseWorld = false;
  bool showGrid = true; ///< View > Grid: draw the background grid.
  bool snapToGrid = false; ///< View > Snap to grid: a dragged vertex snaps to
                           ///< the nearest visible grid line.

  /// View > Grid size: fixed grid spacing in metres (0.5 / 1 / 2). Replaces
  /// the old zoom-adaptive spacing — the grid keeps this size at every zoom.
  float gridSizeMeters = 1.0f;

  /// Which representation the viewport renders (View > Runtime view).
  enum class ViewMode {
    kDefinition, ///< Authored rooms (the edit buffer).
    kRuntime,    ///< Compiled environment (walls + doors).
  };
  ViewMode viewMode = ViewMode::kDefinition;

  // --- Selection (-1 = none; room/door/agent are buffer/spec indices, wall
  // is a runtime index). The four are mutually exclusive: at most one is
  // non-negative at a time (selecting one clears the other three), so the
  // Inspector shows exactly one selection. -----------------------------------
  int selectedRoom = -1;
  int selectedDoor = -1;
  /// Index into \c env.walls() — a *runtime* index, only meaningful in the
  /// Runtime view. Wall indices are not stable across compiles (walls are
  /// re-derived from the buffer), so this is dropped on the next compile
  /// unless the wall it pointed at is unchanged.
  int selectedWall = -1;
  /// Index into \c session.placements() of the selected agent (-1 = none).
  /// Placement order is stable across recompiles (specs survive; only the
  /// world's entity tokens are re-minted).
  int selectedAgent = -1;

  /// Tool > Place agent toggle: while on (and compiled with a clean buffer),
  /// a left-click that isn't a vertex drag places an agent; clicking an
  /// existing agent selects it. See sim_session.hpp.
  bool placeAgentMode = false;

  /// The Place-agent tool's kind (SIM-106): false = a character placement
  /// (places from the character definition pool, the shared Observer
  /// fallback included), true = a threat placement (places from the threat
  /// definition pool — threats have no shared fallback, so no usable
  /// selection refuses the click with an explanation). The toolbar owns the
  /// toggle; the viewport owns the click.
  bool placeAsThreat = false;

  // --- Character definitions (SIM-074) ---------------------------------------
  // Session state the Characters panel authors; never serialised. The
  // selection is what Place agent places from; the draft absorbs the
  // panel's typed values and writes them through to the session (the
  // validated source of truth) when valid. See sim_session.hpp (the
  // authored character definitions).

  /// Index into \c session.characterDefinitions() of the definition the
  /// Characters panel edits and Place agent places from (-1 = none → the
  /// shared Observer definition). Tombstoned and stale indices resolve to
  /// none (\c placeDefinitionIndex).
  int selectedDefinition = -1;

  /// The selected definition's draft values: the editing widgets own these
  /// (imgui needs stable addresses across frames). Synced from the session
  /// when \c definitionDraftOwner differs from \c selectedDefinition, and
  /// written through via \c SimSession::updateCharacterDefinition when they
  /// differ from the session's copy.
  std::string definitionDraftName;
  std::array<int, kAttributeCount> definitionDraftAttributes{};
  std::array<int, kPersonalityTraitCount> definitionDraftTraits{};
  int definitionDraftOwner = -1;

  /// \brief The definition index the Place-agent tool places from: the
  /// selected authored definition, or \c kNoCharacterDefinition (the shared
  /// Observer) when nothing usable is selected — tombstoned and stale
  /// indices resolve to the fallback.
  std::size_t placeDefinitionIndex() const noexcept {
    const auto &defs = session.characterDefinitions();
    if (selectedDefinition < 0 ||
        static_cast<std::size_t>(selectedDefinition) >= defs.size() ||
        defs[static_cast<std::size_t>(selectedDefinition)].deleted) {
      return kNoCharacterDefinition;
    }
    return static_cast<std::size_t>(selectedDefinition);
  }

  // --- Threat definitions (SIM-106) ------------------------------------------
  // Session state the Characters panel's threat section authors; never
  // serialised. The mirror of the character-definition block above, for
  // the threat kind: the selection is what Place threat places from; the
  // draft absorbs the panel's typed values and writes them through to the
  // session (the validated source of truth) when valid. See sim_session.hpp
  // (the authored threat definitions).

  /// Index into \c session.threatDefinitions() of the definition the
  /// threat section edits and Place threat places from (-1 = none).
  /// Tombstoned and stale indices resolve to none
  /// (\c placeThreatDefinitionIndex).
  int selectedThreatDefinition = -1;

  /// The selected threat definition's draft values: the editing widgets own
  /// these (imgui needs stable addresses across frames). Synced from the
  /// session when \c threatDefinitionDraftOwner differs from
  /// \c selectedThreatDefinition, and written through via
  /// \c SimSession::updateThreatDefinition when they differ from the
  /// session's copy.
  std::string threatDefinitionDraftName;
  std::array<int, kAttributeCount> threatDefinitionDraftAttributes{};
  // The capability flags (the engine's ThreatCapabilities field order).
  bool threatDefinitionDraftCanAttack = false;
  bool threatDefinitionDraftCanHide = false;
  bool threatDefinitionDraftCanRetreat = false;
  bool threatDefinitionDraftCanSearch = false;
  bool threatDefinitionDraftCanGuard = false;
  // The authored senses (the engine's ThreatSenses — float ranges, the
  // engine's own width; imgui's DragFloat wants float*).
  bool threatDefinitionDraftVision = false;
  float threatDefinitionDraftVisionRange = 0.0f;
  bool threatDefinitionDraftHearing = false;
  float threatDefinitionDraftHearingRange = 0.0f;
  /// The priority scales, indexed by ObjectiveType (the engine's array
  /// shape). The \c kAvoidArea slot is never edited and never exported —
  /// the format refuses that scale by name (the deferred objective type);
  /// it stays at the neutral value.
  std::array<float, kObjectiveTypeCount> threatDefinitionDraftPriorityScale{};
  // The attack configuration (the engine's ThreatAttackProperties).
  int threatDefinitionDraftDamage = 0;
  float threatDefinitionDraftAccuracy = 0.0f;
  int threatDefinitionDraftOwner = -1;

  /// \brief The threat definition index the Place-threat tool places from:
  /// the selected authored threat definition, or \c kNoCharacterDefinition
  /// when nothing usable is selected — tombstoned and stale indices resolve
  /// to the sentinel, which a threat placement refuses (threats have no
  /// shared fallback definition; the viewport explains).
  std::size_t placeThreatDefinitionIndex() const noexcept {
    const auto &defs = session.threatDefinitions();
    if (selectedThreatDefinition < 0 ||
        static_cast<std::size_t>(selectedThreatDefinition) >= defs.size() ||
        defs[static_cast<std::size_t>(selectedThreatDefinition)].deleted) {
      return kNoCharacterDefinition;
    }
    return static_cast<std::size_t>(selectedThreatDefinition);
  }

  // --- Starting-state draft (SIM-075) ----------------------------------------
  // The selected placement's seed draft: fear/health/fatigue (0–100). The
  // widgets own these (imgui needs stable addresses across frames); synced
  // from the session's spec when \c seedDraftOwner differs from
  // \c selectedAgent, and written through via \c SimSession::seedState when
  // they differ from the spec — applied live when the placement is spawned,
  // and re-applied at every recompile (the fresh-run model).

  int seedDraftFear = 0;
  int seedDraftHealth = 100;
  int seedDraftFatigue = 0;
  int seedDraftOwner = -1;

  // --- Objectives draft (SIM-095) ------------------------------------------
  // The selected placement's new-objective draft: the label, the type (an
  // index into the five-kind vocabulary, in the enum's declared order),
  // and the target triple. The widgets own these (imgui needs stable
  // addresses across frames); reset when \c objDraftOwner differs from
  // \c selectedAgent (the seed/relationship draft pattern:
  // order-independent, re-syncing on stamp mismatch), and written
  // through via SimSession::addPlacementObjective. The followed instance
  // is held as a placement index (the relationship draft's pattern) and
  // resolved to its label at Add.
  std::string objDraftLabel;
  int objDraftType = 0;      ///< Index into the five-kind vocabulary.
  std::string objDraftRoom;  ///< kRoom: the room's name.
  int objDraftInstance = -1; ///< kInstance: the followed placement index.
  double objDraftX = 0.0;    ///< kPoint: the point's x.
  double objDraftY = 0.0;    ///< kPoint: the point's y.
  int objDraftOwner = -1;

  // --- Relationship draft (SIM-076) ------------------------------------------
  // The selected placement's outgoing-relationship draft: the target
  // placement index and the five dimension values (0–100). The widgets own
  // these (imgui needs stable addresses across frames); synced from the
  // session's specs when the owner stamps differ from the current picks,
  // and written through via SimSession::setRelationship on Apply — applied
  // live and re-applied at every recompile (the fresh-run model). The
  // stamps follow selectedAgent and the target pick: either mismatch
  // resyncs — the seed draft's lesson: placement indices are reused by
  // remove/place cycles, and a stale draft must never write onto a
  // different agent's pair. Removal sites drop the pick outright
  // (resetRelationshipDraft); the section's use-time validation is the
  // belt-and-braces.

  /// The chosen target placement index (-1 = unset); validated at use time
  /// (out of range, the selection itself, or an unspawned placement read
  /// as unset).
  int relDraftTarget = -1;
  /// The five dimension drafts, indexed by RelationshipDimension
  /// (\c kAllRelationshipDimensions is in enum order, so the index is the
  /// value).
  std::array<int, kRelationshipDimensionCount> relDraftValues{};
  /// Owner stamps: the selection and target pick the drafts were last
  /// synced to (-1 = never); a mismatch forces a resync from the specs.
  int relDraftAgentOwner = -1;
  int relDraftTargetOwner = -1;

  // --- Scenario authoring drafts (SIM-091) ----------------------------------
  // The Scenario panel's Add-assertion form picks: the instance (a
  // placement index), the objective (a slot within that placement's
  // objectives) and the expected outcome (the scenario::Outcome value).
  // Validated at use time against the current placements (the removal
  // sites drop the picks — resetScenarioDraft; a stale index would
  // otherwise silently point at a different placement's objective, the
  // relationship draft's lesson). Never serialised.

  int scenarioDraftInstance = -1;  ///< Placement index (-1 = unset).
  int scenarioDraftObjective = -1; ///< Objective slot (-1 = unset).
  int scenarioDraftExpect = 0;     ///< scenario::Outcome value (0 = completed).

  // --- Decision view (SIM-018–025) ------------------------------------------
  // The panel's own transient state: what the issue/planner controls are
  // configured for, the last plan result, and the decision probe's stage
  // snapshots. Buffer room indices map through \c report().roomIds at action
  // time; the plan result and the probe snapshots are compile-bound (dropped
  // by the next Apply & compile); while \c bufferDirty the actions are gated
  // stale. Never serialised. See sim_session.hpp (the M2 decision surface).

  /// The objective type the issue/planner controls are configured for.
  ObjectiveType decisionObjectiveType = ObjectiveType::kMoveToLocation;

  /// kMoveToLocation's destination: a **buffer room index** (-1 = unset),
  /// mapped through \c report().roomIds at action time — the same
  /// spec-vs-world discipline as \c AgentPlacement::bufferRoom.
  int decisionTargetRoom = -1;

  /// kFollow's target: a **placement index** (-1 = unset) — the followed
  /// agent. Validated against \c placements() at use time (a removed agent
  /// re-indexes the list, like the destination's rooms).
  int decisionFollowAgent = -1;

  /// kInvestigate's point / kAvoidArea's centre, and kAvoidArea's radius.
  Vec2 decisionPoint{5.0f, 5.0f};
  float decisionRadius = 2.0f;

  /// The manual issuance's explicit priority (insertObjective's priority).
  float issuePriority = 0.5f;

  /// The last planner result (the Planner section's Plan button). A
  /// snapshot of one compile: \c hasPlanResult gates rendering; the next
  /// Apply & compile drops it (the path result's discipline).
  bool hasPlanResult = false;
  PlanResult planResult{};
  /// The search bounds the last plan ran under (SIM-085): captured with
  /// the result at the Plan press — the session resolves the agent's
  /// intelligence-scaled reach through one rule for the planner and for
  /// this readout, so the two can never disagree — and dropped wherever
  /// the result drops (the same compile-bound discipline).
  PlanningBounds planBounds{};

  /// Draw the planner result's shape in the viewport (goal-room walls,
  /// door markers). The checkbox owns the flag; the result's presence gates
  /// the drawing.
  bool showPlanOverlay = false;

  /// The decision probe's stage snapshots — each stage button stores what it
  /// produced (a stage invalidates every snapshot downstream of it), so the
  /// panel can read the chain one step at a time.
  bool hasProbeGenerated = false;
  std::vector<ObjectiveCandidate> probeGenerated;
  bool hasProbeSet = false;
  ObjectiveCandidateSet probeSet{};
  bool hasProbeScores = false;
  ObjectiveScoreSet probeScores{};
  /// The Score stage's context snapshot (SIM-084): set exactly when
  /// \c hasProbeScores is (the Score button writes both), dropped wherever
  /// the scores drop — the selection change included (the probe belongs to
  /// the agent that was selected when the stages ran).
  std::optional<ProbeContextSnapshot> probeContext;
  bool hasProbeDecision = false;
  SelectionDecision probeDecision{};
  bool hasProbeCommit = false;
  SelectionCommitResult probeCommit = SelectionCommitResult::kFailed;

  // --- Scenario run (SIM-090) ----------------------------------------------
  /// The cached verdicts of the last \c SimSession::evaluateScenario.
  ///
  /// Compile-bound, like the decision view's snapshots: the verdicts
  /// describe the evidence the run collected against the world the last
  /// compile built, so they drop at the next Apply & compile / load / New
  /// (\c resetScenarioVerdicts). The Scenario panel renders these — it
  /// never re-derives a verdict (the lifted evaluator's rule, SIM-088).
  /// \c hasScenarioVerdicts distinguishes "not evaluated yet" (the
  /// panel's ready state) from "evaluated, list empty" (the loader refuses
  /// empty assertion lists, so the empty-with-flag state is
  /// defense-in-depth).
  bool hasScenarioVerdicts = false;
  std::vector<scenario::AssertionResult> scenarioVerdicts;
  /// The session turn count when the verdicts were evaluated (SIM-090):
  /// the panel says so, and flags the cache when turns have run since —
  /// the snapshot's honesty without hiding the verdicts. -1 when never
  /// evaluated.
  int scenarioVerdictsAtTurn = -1;

  // --- Play Scenario (SIM-098) ------------------------------------------------
  /// The Play Scenario window's state — a **separate** play session, freshly
  /// built from the scenario each time the window opens (a fresh SimSession
  /// compiled against the current buffer; the authoring session and its
  /// document are never touched), plus the play pane's own camera and agent
  /// pick (SIM-099's map pane) and the run's verdict cache. Fully ephemeral:
  /// closing the window drops the session and all runtime state with it,
  /// and reopening builds a fresh, deterministic run (the scenario's seed).
  ///
  /// A null \c session is the closed state — there is no separate open flag:
  /// the window exists exactly when a play session does.
  struct PlayState {
    std::unique_ptr<SimSession> session; ///< The play session (null = closed).
    ViewportCamera camera{};             ///< The play pane's camera (SIM-099).
    int selectedAgent = -1;              ///< Play-local agent pick (SIM-099).

    /// SIM-100: scroll the matching card into view — raised by the map
    /// pane's selection click, consumed by the card column when it reaches
    /// that card (the one-shot request pattern, as \c openPlayRequest).
    /// Reset with the run (a restart's fresh selection scrolls nothing).
    bool cardScrollPending = false;

    /// SIM-101: one "Add objective" form draft per placement — the inline
    /// issuance widget's state, indexed by placement index (placements are
    /// fixed mid-play: the modal blocks the editor, so the indices cannot
    /// shift under a draft). Sized when the window opens, drafts reset with
    /// the run (a restarted run earns its objectives fresh). No label: the
    /// runtime objective vocabulary keeps none — the scenario format's
    /// label is a load-time assertion handle, consumed into the evaluator's
    /// map, never stored on an instance (both the loader's and the
    /// runner's issuance paths build label-less definitions).
    struct IssueForm {
      bool open = false; ///< The form is revealed (the button toggles it).
      int type = 0;      ///< Index into kDecisionObjectiveTypes.
      int room = -1;     ///< Buffer room index (MoveToLocation; -1 = pick).
      int follow = -1;   ///< Placement index (Follow; -1 = pick).
      float x = 0.0f;    ///< Investigate point / AvoidArea centre x.
      float y = 0.0f;    ///< Investigate point / AvoidArea centre y.
      float radius = 1.0f; ///< AvoidArea radius (metres).
      /// The explicit priority (the API refuses silent defaults) —
      /// pre-filled with the house player-issuance value, editable. NOT the
      /// definition's \c priorityDefault (0.0, a scoring seed).
      float priority = kPlayerOrderPriority;
    };
    std::vector<IssueForm> issueForms;

    /// SIM-099 map-pane input: the play pane's own right-press → pan state
    /// machine and clean-click anchor — the Viewport's interactions, its own
    /// state. The two panes never share a camera or a gesture.
    struct MapInput {
      bool rightPending = false; ///< Right pressed over the pane, pre-threshold.
      bool panning = false;      ///< Past the drag threshold: panning.
      bool leftPressed = false;  ///< Left pressed over the pane: click anchor.
      float rightPressX = 0.0f;  ///< Right press anchor (pan threshold).
      float rightPressY = 0.0f;
      float leftPressX = 0.0f;   ///< Left press anchor (clean-click check).
      float leftPressY = 0.0f;
      float lastX = 0.0f;        ///< Previous mouse position (pan deltas).
      float lastY = 0.0f;
    };
    MapInput mapInput;

    /// SIM-099: fit the play camera to the buffer on the pane's first draw
    /// (the Viewport's cameraFitPending pattern — the pane's size is only
    /// known once it draws). Open sets it; Restart keeps the view.
    bool cameraFitPending = false;

    /// The run's verdict cache — evaluated once the turn limit is reached,
    /// through the session's own evaluator (the lifted evaluator's rule: the
    /// shell renders verdicts, never re-derives them). A restart drops them:
    /// the fresh run earns them by running (SIM-090's discipline).
    bool hasVerdicts = false;
    std::vector<scenario::AssertionResult> verdicts;
    /// The play session's turn count when the verdicts were evaluated. -1
    /// when never evaluated.
    int verdictsAtTurn = -1;

    /// \brief One line of the play window's action log.
    struct LogLine {
      int turn = 0;    ///< The turn the event was delivered on.
      std::string text; ///< The formatted line (the shell's formatter).
    };
    /// The play window's action log: what each agent did, turn by turn —
    /// appended from the session's per-turn event log after every stepped
    /// turn (the action-execution, movement, room-entry and objective
    /// lifecycle families; the M3 state deltas stay out — they are not
    /// actions), capped for readability (the editor is not a replay
    /// recorder). Run-scoped: a restart (or a reopen) drops it with the
    /// run, like the verdict cache.
    std::vector<LogLine> log;
    /// One-shot: the log strip scrolls to the newest line on the next draw
    /// (the cardScrollPending pattern).
    bool logScrollPending = false;
  };
  PlayState play;

  /// One-shot: open the Play Scenario window. The toolbar's Play Scenario
  /// button raises it after the play session is built; drawModals consumes
  /// it (mirroring openConfirmRequest — the popup is never asked to open
  /// from inside another popup's frame).
  bool openPlayRequest = false;

  // --- Turn view (phase-by-phase turn stepping) ----------------------------
  // The Turn panel walks the session's scheduler turn one phase — or, inside
  // phase 4, one system — at a time. The walk itself lives in the session
  // (SimSession's turn cursor); the only UI state here is whether the
  // expandable phase-3 (scheduled work) and phase-4 (system update) rows are
  // open. Never serialised.

  /// Whether the Turn panel's phase-4 (system update) row is expanded to
  /// show its systems individually.
  bool turnPhase4Expanded = false;

  /// Whether the Turn panel's phase-3 (scheduled work) row is expanded to
  /// show its due scheduled tasks.
  bool turnScheduledExpanded = false;

  // --- Path tool (test-only path visualisation) ---------------------------
  // A path is generated against the compiled environment and drawn only in
  // the Runtime view (doors on the route); rooms are never highlighted and
  // nothing is executed or serialised. See path_tool.hpp.
  /// Buffer room indices picked as the path endpoints (-1 = unset).
  int pathFrom = -1;
  int pathTo = -1;
  /// Outcome of the last Find path, computed against the last compile.
  /// \c hasPathResult gates rendering; while \c bufferDirty is set the
  /// result is stale (the buffer is newer than the compile it reflects).
  bool hasPathResult = false;
  EditorPathResult pathResult;

  // --- UI state -------------------------------------------------------------
  /// Path of the file currently loaded or saved. The native file dialogs
  /// default to its folder (and file name for Save).
  std::string pathInput;
  /// Path of the last scenario loaded or saved (SIM-089; the save side is
  /// SIM-098): the scenario dialog defaults to its folder, and Play
  /// Scenario's gate rests on it — a non-empty path names the file the held
  /// scenario lives at (loaded from, or exported to). From-scratch holds
  /// (New Scenario / Open Blueprint) clear it, so Play never loads a stale
  /// file. The scenario's blueprint rides in \c pathInput (it is the open
  /// document).
  std::string scenarioPathInput;
  std::string statusMessage; ///< Last validation / operation message.

  /// One-shot request for a native file dialog (File > Open Blueprint /
  /// Save Blueprint / Open Scenario / Save Scenario). The menu raises the
  /// flag; the main loop runs the dialog outside the imgui frame, because
  /// the platform dialog blocks in its own modal loop and would strand the
  /// imgui window stack mid-frame.
  enum class FileDialog { kNone, kOpen, kSave, kScenario, kSaveScenario };
  FileDialog pendingFileDialog = FileDialog::kNone;

  /// Destructive-action confirmation (New; Load over unsaved work; Open
  /// Scenario over unsaved work — SIM-089).
  enum class ConfirmAction { kNone, kNew, kNewScenario, kLoad, kLoadScenario };
  ConfirmAction confirmAction = ConfirmAction::kNone;
  bool openConfirmRequest = false; ///< One-shot: open the confirm popup.
  std::string pendingLoadPath;     ///< Load target stashed behind the confirm.
  std::string pendingScenarioPath; ///< Scenario target stashed behind the confirm.

  /// Message dialog: the visible explanation for a refused operation (Save
  /// Scenario's gate refusals and export errors). The status bar's quiet
  /// refusal line is easy to miss; this modal is not — the user must
  /// acknowledge it, and it lists every issue. Opened one-shot via
  /// openMessageRequest (rendered in drawModals, mirroring the confirm
  /// popup).
  bool openMessageRequest = false;
  std::string messageTitle;              ///< The dialog's heading.
  std::vector<std::string> messageLines; ///< The issues, one per entry.
};

/// \brief Run the editor GUI (imgui docking + GLFW + OpenGL3).
///
/// Blocks until the window closes; returns the process exit code. If
/// \c loadPath or \c scenarioPath is non-empty, it is loaded at startup
/// (the two are mutually exclusive — a scenario brings its own blueprint);
/// a failed load shows its errors in the status bar and leaves an empty
/// session open (the tool must never die on a bad file).
int runApp(const std::string &loadPath, const std::string &scenarioPath);

// --- Viewport panel (viewport.cpp) ------------------------------------------

/// \brief Fit the camera so every room is visible with a margin.
void fitCameraToBuffer(AppState &state);

/// \brief The camera that fits \p buffer's rooms into a panel of the given
/// content size — the computation \c fitCameraToBuffer performs, extracted
/// so the play pane's own camera fits the same framing (SIM-099).
ViewportCamera fitCameraForBuffer(const EditBuffer &buffer, float panelW,
                                  float panelH);

/// \brief Render the viewport panel body: grid, then either the definition
/// view (room outlines / fills / vertices) or the runtime view (compiled
/// walls + endpoint markers + door markers), plus the ghost door and all
/// authoring input. Call inside the dockable "Viewport" window.
void renderViewportPanel(AppState &state);

} // namespace editor
} // namespace barricade