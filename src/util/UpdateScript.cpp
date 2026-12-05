#include "util/UpdateScript.hpp"

#include <cerrno>
#include <cstdint>
#include <string>
#include <system_error>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <process.h>
#else
#include <fcntl.h>
#include <spawn.h>
#include <unistd.h>

extern char **environ;
#endif

namespace launcher::util {
namespace {

std::string errorText(int code) {
  return std::error_code(code, std::generic_category()).message();
}

std::string shellLiteral(const std::string &value) {
  std::string quoted = "'";
  for (const char character : value) {
    if (character == '\'')
      quoted += "'\\''";
    else
      quoted += character;
  }
  quoted += "'";
  return quoted;
}

} // namespace

std::string renderUpdateApplyScript(const std::string &pakDirectory,
                                    const std::string &stagedDirectory) {
  return "#!/bin/sh\n"
         "# Written by MRG Player: swaps in the pak it just unpacked.\n"
         "target=" + shellLiteral(pakDirectory) + "\n"
         "staged=" + shellLiteral(stagedDirectory) + "\n"
         "old=\"$target.old\"\n"
         "i=0\n"
         "while ps | grep -q \"[m]rg-player\"; do\n"
         "  sleep 1\n"
         "  i=$((i + 1))\n"
         "  if [ $i -gt 60 ]; then exit 1; fi\n"
         "done\n"
         "rm -rf \"$old\"\n"
         "mv \"$target\" \"$old\" || exit 1\n"
         "if mv \"$staged\" \"$target\"; then\n"
         "  rm -rf \"$old\"\n"
         "else\n"
         "  rm -rf \"$target\"\n"
         "  mv \"$old\" \"$target\"\n"
         "  exit 1\n"
         "fi\n";
}

bool launchUpdateApplyScript(const std::string &scriptPath,
                             std::string &error) {
  error.clear();
#if defined(_WIN32)
  // _spawnvp joins argv into a command line, so keep the path as one quoted
  // argument. Windows file names cannot contain a double quote.
  const std::string quotedPath = "\"" + scriptPath + "\"";
  char program[] = "sh";
  char *arguments[] = {program, const_cast<char *>(quotedPath.c_str()),
                       nullptr};
  const intptr_t child = _spawnvp(_P_NOWAIT, program, arguments);
  if (child == -1) {
    error = "Cannot start the update: " + errorText(errno);
    return false;
  }
  CloseHandle(reinterpret_cast<HANDLE>(child));
#else
  char program[] = "sh";
  char *arguments[] = {program, const_cast<char *>(scriptPath.c_str()),
                       nullptr};
  posix_spawn_file_actions_t actions;
  const int actionError = posix_spawn_file_actions_init(&actions);
  if (actionError != 0) {
    error = "Cannot start the update: " + errorText(actionError);
    return false;
  }
  posix_spawn_file_actions_addopen(&actions, STDOUT_FILENO, "/dev/null",
                                   O_WRONLY, 0);
  posix_spawn_file_actions_addopen(&actions, STDERR_FILENO, "/dev/null",
                                   O_WRONLY, 0);
  pid_t child = 0;
  const int spawned = posix_spawnp(&child, program, &actions, nullptr,
                                   arguments, environ);
  posix_spawn_file_actions_destroy(&actions);
  if (spawned != 0) {
    error = "Cannot start the update: " + errorText(spawned);
    return false;
  }
#endif
  return true;
}

} // namespace launcher::util
