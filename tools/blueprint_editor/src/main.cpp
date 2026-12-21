// Issue #69: entry point for the blueprint editor.
//
// Two modes:
//   - GUI (default, or --load FILE / --scenario FILE): the imgui docking
//     editor. --scenario opens the editor with a scenario loaded (its
//     blueprint becomes the open document, SIM-089).
//   - --check FILE: headless load -> rebuild -> compile; exits 0 only if
//     the file loaded AND every room/door rebuilt cleanly. CI runs this
//     over every fixture (acceptance criterion 6).

#include "barricade_editor/app.hpp"
#include "barricade_editor/editor_file.hpp"
#include "barricade_editor/rebuild.hpp"
#include "barricade/world/environment.hpp"

#include <cstdio>
#include <string>

namespace {

void printUsage(const char *argv0) {
  std::fprintf(stderr,
               "usage: %s [--load FILE.json | --scenario FILE.json]"
               " | --check FILE.json\n"
               "  --load FILE.json      open the editor with FILE.json loaded\n"
               "  --scenario FILE.json  open the editor with the scenario (and"
               " its blueprint) loaded\n"
               "  --check FILE.json     headless validation (exit 0 = ok)\n",
               argv0);
}

/// \brief Headless check (acceptance criterion 6): load, rebuild, compile.
///
/// Exit code: 0 only when the file parsed and every room/door survived
/// the rebuild; 1 otherwise (parse errors, skipped rooms/doors). The
/// windowing stack is never touched on this path.
int headlessCheck(const std::string &path) {
  using barricade::editor::EditBuffer;
  using barricade::Environment;
  using barricade::editor::FileLoadResult;
  using barricade::editor::RebuildReport;
  using barricade::editor::loadBlueprintFile;
  using barricade::editor::rebuildBlueprint;

  std::printf("barricade blueprint check: %s\n", path.c_str());

  EditBuffer buffer;
  FileLoadResult load = loadBlueprintFile(path, buffer);
  if (!load.ok) {
    for (const std::string &error : load.errors) {
      std::printf("  error: %s\n", error.c_str());
    }
    std::printf("FAIL: %s\n", path.c_str());
    return 1;
  }

  const RebuildReport report = rebuildBlueprint(buffer);
  Environment env;
  env.compile(report.blueprint);

  std::printf("  rooms: %zu loaded, %zu skipped\n", buffer.roomCount(),
              report.skippedRooms);
  std::printf("  doors: %zu loaded, %zu skipped\n", buffer.doorCount(),
              report.skippedDoors);
  std::printf("  compiled: %zu wall(s), %zu door(s)\n", env.walls().size(),
              env.doorsRuntime().size());

  for (const std::string &message : report.messages) {
    std::printf("  note: %s\n", message.c_str());
  }

  if (!report.clean()) {
    std::printf("FAIL: %s (%zu room(s), %zu door(s) skipped)\n", path.c_str(),
                report.skippedRooms, report.skippedDoors);
    return 1;
  }
  std::printf("OK: %s\n", path.c_str());
  return 0;
}

} // namespace

int main(int argc, char **argv) {
  std::string loadPath;
  std::string scenarioPath;
  std::string checkPath;
  for (int i = 1; i < argc; ++i) {
    const std::string arg = argv[i];
    if ((arg == "--check" || arg == "--load" || arg == "--scenario") &&
        i + 1 >= argc) {
      std::fprintf(stderr,
                   "blueprint_editor: %s needs a FILE.json argument\n",
                   arg.c_str());
      printUsage(argv[0]);
      return 2;
    }
    if (arg == "--check") {
      checkPath = argv[++i];
    } else if (arg == "--load") {
      loadPath = argv[++i];
    } else if (arg == "--scenario") {
      scenarioPath = argv[++i];
    } else if (arg == "--help" || arg == "-h") {
      printUsage(argv[0]);
      return 0;
    } else {
      std::fprintf(stderr, "blueprint_editor: unrecognized argument '%s'\n",
                   arg.c_str());
      printUsage(argv[0]);
      return 2;
    }
  }

  if (!checkPath.empty() && (!loadPath.empty() || !scenarioPath.empty())) {
    std::fprintf(stderr,
                 "blueprint_editor: --check and --load/--scenario are mutually exclusive\n");
    printUsage(argv[0]);
    return 2;
  }
  if (!loadPath.empty() && !scenarioPath.empty()) {
    std::fprintf(stderr,
                 "blueprint_editor: --load and --scenario are mutually exclusive"
                 " (a scenario brings its own blueprint)\n");
    printUsage(argv[0]);
    return 2;
  }

  if (!checkPath.empty()) {
    return headlessCheck(checkPath);
  }

  return barricade::editor::runApp(loadPath, scenarioPath);
}