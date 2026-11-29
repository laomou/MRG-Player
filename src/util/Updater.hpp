#pragma once

#include <memory>
#include <string>

namespace launcher::util {

// Where the update flow is. Both phases run on a worker so a slow host cannot
// freeze the menu; the owner reads this instead of waiting.
enum class UpdatePhase {
  Idle,         // Nothing has run yet.
  Checking,     // Asking GitHub for the release list.
  UpToDate,     // The newest release is the one that is running.
  Available,    // A newer release exists; nothing has been fetched yet.
  Downloading,  // Fetching the archive and its checksums.
  Staged,       // The new pak is unpacked and ready to be swapped in.
  Failed,       // Something went wrong; message says what.
};

struct UpdateStatus {
  UpdatePhase phase = UpdatePhase::Idle;
  std::string version;  // The newer version, from Available onwards.
  std::string message;  // What to tell the player.
};

// Checks GitHub for a newer release and, when asked, stages it beside the
// running pak. A running executable cannot be replaced underneath itself, so
// the swap is left to a small shell script that waits for this process to exit.
class Updater {
public:
  struct Paths {
    // The pak directory that is running, e.g. /mnt/SDCARD/Apps/MRGPlayer.
    std::string pakDirectory;
    // Scratch space on the same volume, e.g. <data>/update.
    std::string workDirectory;
  };

  Updater() = default;
  ~Updater() = default;
  Updater(const Updater &) = delete;
  Updater &operator=(const Updater &) = delete;

  // False when a phase is already running or the arguments are unusable.
  bool startCheck(std::string currentVersion, Paths paths, std::string caBundle,
                  bool allowInsecure);

  // Stages the release the last check found. False when nothing is available.
  bool startInstall(std::string caBundle, bool allowInsecure);

  [[nodiscard]] bool busy() const;

  // True once when a worker finished, so the caller can repaint and speak.
  bool poll(UpdateStatus &status);

  // Writes the swap script next to the staged pak. Only valid after Staged.
  [[nodiscard]] bool writeApplyScript(std::string &scriptPath,
                                      std::string &error) const;

private:
  struct State;

  // Workers reach the result through the shared state, never through ``this``:
  // the owner may quit while a check is still in flight.
  static void completeOn(const std::shared_ptr<State> &state, UpdatePhase phase,
                         std::string version, std::string message);

  std::shared_ptr<State> state_;
};

} // namespace launcher::util
